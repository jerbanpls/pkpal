// SPDX-License-Identifier: GPL-3.0-or-later
// The clock model behind time:u, time:a, time:s and time:r (S3c): host time, the offsets, start-up, host sleep and the time zone
// rule. The services and the time shared memory are in time_service.cpp.
//
// Model (one process-wide state, guarded by one mutex):
//   * posix time of a clock = host UTC (GetSystemTimePreciseAsFileTime) + that clock's offset. The user and the local clock share the
//     local offset (on the console the user clock is the local clock); the network and the ephemeral network clock have their own.
//   * steady clock: ticks since start-up (clock::ticks, 31.25 MHz on Switch 2, 1 tick = 32 ns) + the base + the internal offset + the
//     test offset (both in ns, TimeSpanType). The base is the host RTC value at start-up (seconds since 2000-01-01, as GetRtcValue),
//     so the steady clock carries on across runs like the console's, which is RTC-backed and survives reboots: a SteadyClockTimePoint
//     the game saved in an earlier run still measures real elapsed time. Seconds are the floor of the sum; the sequence is monotonic.
//   * every change of an offset rewrites the shared memory, so the guest's fast GetCurrentTime path sees the same values.
//   * host sleep ([time] resync, PR #172): the host counter behind clock::ticks stops while the host sleeps under Proton
//     (CLOCK_MONOTONIC), so with the game open across a sleep every clock fell behind by the nap until the next launch. A watcher
//     compares host UTC with the steady clock every 2 s; when the gap grew by more than 2 s the steady clock gets the difference
//     (sleep_ns: the console's RTC-backed steady clock runs on through sleep) and the shared memory is written again. A host clock
//     set back only rewrites the contexts: the steady clock never runs backwards.
//
// Which block the game reads: the game's SDK (nn::time::detail::SharedMemoryClient in the sdk module) does NOT read the steady
// context at 0x000 any more. GetStandardSteadyClockCurrentTimePoint, CalculateSystemClockCurrentTime and ...CurrentTimespec all take
// the steady time from the ContinuousAdjustmentTimePoint (disassembly, sdk +0x557160, +0x5572c0, +0x5576c0):
//     raw  = ConvertToTimeSpan(GetSystemTick())                  (ns since host boot here: QueryPerformanceCounter)
//     adj  = base_offset + (((raw - clock_offset) * multiplier) >> divisor_log2)
//     adj  = multiplier < 0 ? max(adj, limit_offset) : min(adj, limit_offset)
//     steady = (raw + adj) / 1e9 s,  posix = context.offset + steady   (context and adjustment uuids must match)
// i.e. the adjustment slews from base_offset towards limit_offset. Our old values (multiplier 1,
// base 0, limit 0) gave adj = 0, so the game's steady clock was the raw host counter: every local time it showed was off by
// (host counter at start-up - the runtime's steady time), +29 h on a handheld up for a day, -52 min on one rebooted 8 min before.
#include <atomic>
#include <chrono>
#include <cstring>
#include <ctime>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#include "nxrt/clock.h"
#include "nxrt/config.h"
#include "nxrt/log.h"
#include "nxrt/text.h"
#include "services_internal.h"
#include "time_internal.h"
#include "timezone.h"

namespace nxrt::services {
namespace timemodel {

constexpr int64_t kMinSteadyBaseSeconds = 3600;                         // floor of the steady base (a host clock set before 2000)

std::mutex& mu() {
    static std::mutex m;
    return m;
}
static State& raw_state() {
    static State s;
    return s;
}

std::string str_of(const char* p, size_t n) {
    size_t l = 0;
    while (l < n && p[l]) ++l;
    return std::string(p, l);
}

// ---- clocks -------------------------------------------------------------------------------------------------------------------
// Console ticks to ns (19.2 MHz: 625 / 12 ns per tick; 31.25 MHz: 32 ns per tick).
static uint64_t raw_ticks_ns() { return clock::now_ns(); }

int64_t host_unix_now() {
#if defined(_WIN32)
    const uint64_t t = clock::wall_filetime();   // 100 ns ticks since 1601-01-01 (the host clock; a fixed epoch + virtual time in deterministic test mode)
    return static_cast<int64_t>((t - 116444736000000000ull) / 10000000ull);
#else
    return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
#endif
}

// Host UTC in ns since 1970 (the watcher needs better than seconds).
static int64_t host_unix_now_ns() {
#if defined(_WIN32)
    const uint64_t t = clock::wall_filetime();
    return static_cast<int64_t>(t - 116444736000000000ull) * 100;
#else
    return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
#endif
}

// Steady time minus raw tick time (ns): what the guest adds to the raw tick to read the steady clock. Negative once the host counter
// is past the steady time; the SDK adds it as a signed value.
int64_t steady_minus_raw_ns(const State& s) {
    return s.base_ns + s.internal_ns + s.test_ns + s.sleep_ns - static_cast<int64_t>(s.tick0_ns) + slew_now_ns(s);
}
int64_t slew_now_ns(const State& s) {
    if (!s.slew_mult) return s.slew_ns;
    return s.slew_ns + ((static_cast<int64_t>(raw_ticks_ns() - s.slew_from_ns) * s.slew_mult) >> kSlewLog2);   // as the SDK works it out
}

static int64_t steady_total_ns(const State& s) { return static_cast<int64_t>(raw_ticks_ns()) + steady_minus_raw_ns(s); }
int64_t steady_secs(const State& s) { return steady_total_ns(s) / 1000000000; }
// The steady clock without the offsets the game or tests set (internal, test) and without the slower clock: what the host counter and the host sleep alone give.
static int64_t host_steady_ns(const State& s) {
    return static_cast<int64_t>(raw_ticks_ns()) + s.base_ns + s.sleep_ns - static_cast<int64_t>(s.tick0_ns);
}

Now now_of(const State& s) {
    Now n{};
    n.host = (host_unix_now_ns() + slew_now_ns(s)) / 1000000000;
    n.steady = steady_secs(s);
    return n;
}

int64_t& delta_of(State& s, Clock c) {
    switch (c) {
        case Clock::Network: return s.network_delta;
        case Clock::Ephemeral: return s.ephemeral_delta;
        default: return s.local_delta;   // user and local share the local offset
    }
}

// ---- time zone rules ----------------------------------------------------------------------------------------------------------
void ensure_hosts(State& s) {
    if (s.hosts_ready) return;
    s.host_rule.assign(tz::kRuleSize, 0);
    s.utc_rule.assign(tz::kRuleSize, 0);
    tz::make_utc_rule(s.utc_rule.data());
    std::string name;
    const bool built = tz::make_host_rule(s.host_rule.data(), &name);
    s.host_name = name.empty() ? std::string("UTC") : name;
    s.hosts_ready = true;
    tz::CalendarTime c{};
    tz::CalendarAdditionalInfo i{};
    const bool ok = tz::to_calendar(s.host_rule.data(), static_cast<int64_t>(std::time(nullptr)), &c, &i);
    NXLOG_I("time", "host time zone %s (%s): now %04d-%02d-%02d %02d:%02d %.8s, UTC%+d s%s", s.host_name.c_str(),
            built ? "rule built" : "no host rule, using UTC", c.year, c.month, c.day, c.hour, c.minute, i.tz_name, i.utc_offset,
            ok ? "" : " (conversion failed)");
}
const uint8_t* device_rule(State& s) {
    ensure_hosts(s);
    return s.device_utc ? s.utc_rule.data() : s.host_rule.data();
}
std::string device_name(State& s) {
    ensure_hosts(s);
    return s.device_utc ? std::string("UTC") : s.host_name;
}
// The location names this runtime can load: "UTC" and the host zone. No tz database is shipped, so these are the only two.
std::vector<std::string> location_names(State& s) {
    ensure_hosts(s);
    std::vector<std::string> v{"UTC"};
    if (s.host_name != "UTC") v.push_back(s.host_name);
    return v;
}
const std::vector<uint8_t>* rule_for_name(State& s, const std::string& name) {
    ensure_hosts(s);
    if (name == "UTC") return &s.utc_rule;
    if (name == s.host_name) return &s.host_rule;
    return nullptr;
}

// ---- shared memory ------------------------------------------------------------------------------------------------------------
uint8_t* shm_base(State& s) { return (s.shm && s.shm->ok()) ? reinterpret_cast<uint8_t*>(static_cast<uintptr_t>(s.shm->host())) : nullptr; }

// Start-up state: offsets zero except the configured local offset, the start tick taken now, the shared memory zeroed and written once.
static void init_locked(State& s) {
    s.tick0_ns = raw_ticks_ns();
    const int64_t rtc = host_unix_now() - kRtcEpochUnix;
    s.base_ns = (rtc > kMinSteadyBaseSeconds ? rtc : kMinSteadyBaseSeconds) * 1000000000ll;
    s.internal_ns = 0;
    s.test_ns = 0;
    s.sleep_ns = 0;
    s.rate = 100;
    s.slew_mult = s.slew_ns = 0;
    // [time] clock_offset (minutes, default 0; issue #203, set from the launcher's Settings, Game clock): the user and local clock
    // run that far ahead of the host clock (behind when negative), as when the console's date and time are set by hand. The game
    // sees that through its clock snapshots like a change the player made (CalculateStandardUserSystemClockDifferenceByUser); the
    // steady and network clocks stay on host time, as on the console. Limited to +-10 years.
    constexpr int64_t kMaxOffsetMinutes = 10ll * 366 * 24 * 60;
    const int64_t offset_min = config_get_int("time", "clock_offset", 0);
    s.local_delta = (offset_min < -kMaxOffsetMinutes ? -kMaxOffsetMinutes : offset_min > kMaxOffsetMinutes ? kMaxOffsetMinutes : offset_min) * 60;
    s.network_delta = 0;
    s.ephemeral_delta = 0;
    s.scope_all = false;
    // [time] clock_scope (test key, default "user"): "all" moves the network and ephemeral network clocks by the same offset, for
    // game code that prefers the network clock. Anything else is "user" (the behaviour above).
    {
        const std::string scope = text::lower(config_get_str("time", "clock_scope", "user"));
        // A game told it is online (net_report_online) must see one date: the network clocks follow the game clock too.
        const bool online = net_report_online();
        if (scope != "user" && scope != "all")
            NXLOG_W("time", "[time] clock_scope = %s is not user or all; using user", scope.c_str());
        if (scope == "all" || online) {
            s.scope_all = true;
            NXLOG_I("time", "time: network clocks follow the game clock's offset (%s)", scope == "all" ? "[time] clock_scope = all" : "all (reporting online)");
            if (s.local_delta) {
                s.network_delta = s.local_delta;
                s.ephemeral_delta = s.local_delta;
            }
        }
    }
    s.auto_correction = false;
    s.device_utc = text::lower(config_get_str("time", "zone", "host")) == "utc";
    s.hosts_ready = false;
    s.host_name.clear();
    s.host_rule.clear();
    s.utc_rule.clear();
    if (!s.shm) s.shm = std::make_unique<ServiceSharedMemory>(kShmSize, "time");
    s.location_updated = steady_secs(s);
    if (uint8_t* b = shm_base(s)) {
        std::memset(b, 0, kShmSize);
        write_page(s);
    }
    s.gap_ns = host_unix_now_ns() - host_steady_ns(s);
    NXLOG_I("time", "steady clock: %lld s at start-up (host RTC base), host counter %llu s, the game adds %lld ns to it",
            static_cast<long long>(steady_secs(s)), static_cast<unsigned long long>(s.tick0_ns / 1000000000ull),
            static_cast<long long>(steady_minus_raw_ns(s)));
    if (s.local_delta)
        NXLOG_I("time", "game clock: %+lld min from the host clock ([time] clock_offset)", static_cast<long long>(s.local_delta / 60));
}

// [time] resync: one check, under mu(). Host UTC - steady time stays fixed while both run; it grows when the host slept (the counter
// stopped) or its clock was set forward, and shrinks when the clock was set back.
constexpr int64_t kResyncNs = 2000000000;   // drift that counts as a sleep or a clock change; under it is jitter
static void resync_locked(State& s) {
    const int64_t gap = host_unix_now_ns() - host_steady_ns(s);
    const int64_t d = gap - s.gap_ns;
    if (d > -kResyncNs && d < kResyncNs) return;
    if (d > 0) s.sleep_ns += d;   // slept (or the clock moved forward): the steady clock catches up, like the console's after sleep
    write_page(s);
    s.gap_ns = host_unix_now_ns() - host_steady_ns(s);
    NXLOG_I("time", "host clock %s %lld s against the steady clock (%s): clocks written again",
            d > 0 ? "ahead by" : "behind by", static_cast<long long>((d > 0 ? d : -d) / 1000000000),
            d > 0 ? "host sleep or clock moved forward; steady clock moved forward" : "host clock set back; steady clock kept");
}

static void start_resync_watcher() {
    static std::once_flag once;
    std::call_once(once, [] {
        if (!config_get_bool("time", "resync", true)) {
            NXLOG_I("time", "resync off: the clocks do not follow a host sleep until the next launch");
            return;
        }
        std::thread([] {
            log_set_thread_name("time-resync");
            for (;;) {
                std::this_thread::sleep_for(std::chrono::seconds(2));
                std::lock_guard<std::mutex> lk(mu());
                State& s = raw_state();
                if (s.created) resync_locked(s);
            }
        }).detach();
    });
}

// Lazily brings the state up (the shared memory needs the kernel region, so nothing is allocated before the first service use).
State& state_locked() {
    State& s = raw_state();
    if (!s.created) {
        s.created = true;
        init_locked(s);
        start_resync_watcher();
    }
    return s;
}

// Registers a command and logs its first 50 calls at Info (service object, command id and name; no arguments).
void tcmd(ipc::Service& s, uint32_t id, const char* name, ipc::CommandFn h) {
    const std::string iface = s.name();
    auto calls = std::make_shared<std::atomic<int>>(0);
    s.on(id, name, [iface, id, name, calls, h = std::move(h)](ipc::Incoming& req, ipc::Outgoing& rsp) -> uint32_t {
        if (calls->load(std::memory_order_relaxed) <= 50) {
            const int n = ++*calls;
            if (n <= 50) NXLOG_I("time", "ask: %s cmd %u %s (call %d)", iface.c_str(), id, name, n);
        }
        return h(req, rsp);
    });
}

}  // namespace timemodel

using namespace timemodel;

// ---- the game clock, moved while the game runs -------------------------------------------------------------------------------
// The same offset as [time] clock_offset, but set at run time (the Time tab of the in-game Options): the game sees it as the player setting
// the console's date and time by hand, so it is told the clocks changed.
namespace timetravel {
int64_t offset() {
    std::lock_guard<std::mutex> lk(mu());
    const State& s = state_locked();
    return s.local_delta + slew_now_ns(s) / 1000000000;
}
int64_t real_now() { return host_unix_now(); }

// The game's view of a unix time under the device zone rule. v = year, month, day, hour, minute, second.
bool local_calendar(int64_t posix, int v[6]) {
    std::lock_guard<std::mutex> lk(mu());
    tz::CalendarTime cal{};
    tz::CalendarAdditionalInfo info{};
    if (!tz::to_calendar(device_rule(state_locked()), posix, &cal, &info)) return false;
    v[0] = cal.year; v[1] = cal.month; v[2] = cal.day; v[3] = cal.hour; v[4] = cal.minute; v[5] = cal.second;
    return true;
}

// The unix time of a date and time in the device zone (the inverse of local_calendar); false for one that does not exist.
bool posix_of_local(int y, int mo, int d, int h, int mi, int64_t* out) {
    std::lock_guard<std::mutex> lk(mu());
    tz::CalendarTime cal{};
    cal.year = static_cast<int16_t>(y); cal.month = static_cast<int8_t>(mo); cal.day = static_cast<int8_t>(d);
    cal.hour = static_cast<int8_t>(h); cal.minute = static_cast<int8_t>(mi); cal.second = 0;
    int64_t times[2] = {0, 0};
    const int n = tz::to_posix(device_rule(state_locked()), cal, times);
    if (n < 1 || n > 2) return false;
    *out = times[0];
    return true;
}

// Moves the game clock to `seconds` from the host clock (0 = real time), limited to +-10 years like [time] clock_offset.
void set_offset(int64_t seconds) {
    constexpr int64_t kMax = 10ll * 366 * 24 * 3600;
    seconds = seconds < -kMax ? -kMax : seconds > kMax ? kMax : seconds;
    std::lock_guard<std::mutex> lk(mu());
    State& s = state_locked();
    if (seconds == s.local_delta && !s.slew_mult && !s.slew_ns) return;
    s.local_delta = seconds;
    s.slew_ns = 0;   // `seconds` is from the host clock: what the slower clock lost is made up; it goes on from here
    s.slew_from_ns = raw_ticks_ns();
    if (s.scope_all) s.network_delta = s.ephemeral_delta = seconds;
    write_page(s);
    s.clock_event.signal();
    NXLOG_I("time", "game clock: now %+lld s from the host clock (host %lld)", static_cast<long long>(seconds), static_cast<long long>(host_unix_now()));
}

uint32_t rate() {
    std::lock_guard<std::mutex> lk(mu());
    return state_locked().rate;
}

// The clocks go on from the time they show now, one second for every percent / 100 of the host's. Back at 100 they keep what they lost.
void set_rate(uint32_t percent) {
    percent = percent < 100 ? 100 : percent > 1000 ? 1000 : percent;
    std::lock_guard<std::mutex> lk(mu());
    State& s = state_locked();
    if (percent == s.rate) return;
    s.rate = percent;
    s.slew_ns = slew_now_ns(s);
    s.slew_from_ns = raw_ticks_ns();
    s.slew_mult = -((static_cast<int64_t>(percent - 100) << kSlewLog2) / percent);
    write_rate(s);
    NXLOG_I("time", "game clock: a second now lasts %u%% of the host's, %lld s behind it so far", percent, static_cast<long long>(-s.slew_ns / 1000000000));
}
}  // namespace timetravel

void time_reset() {
    std::lock_guard<std::mutex> lk(mu());
    State& s = raw_state();
    if (s.created) init_locked(s);
}

}  // namespace nxrt::services
