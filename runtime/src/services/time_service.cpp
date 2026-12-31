// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
// time:u, time:a, time:s and time:r: the service objects over the clock model (time_internal.h), and the shared memory page the
// game's SDK reads the clocks from. Commands and layouts: https://switchbrew.org/wiki/Services_API and libnx time.h.
//
// An object is a table of commands plus what sets it apart (Object: which clock, which rights). The table says what a command needs
// and whether it moves a clock; run() does the common part: lock, right, command, page.
#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstring>
#include <iterator>
#include <mutex>

#include "services_internal.h"
#include "time_internal.h"
#include "timezone.h"

namespace nxrt::services {
namespace timemodel {
namespace {

constexpr uint32_t kNoRight = res(116, 1);
constexpr uint32_t kForeignClock = res(116, 102);
constexpr uint32_t kRuleBufferSize = res(116, 902);
constexpr uint32_t kNotConvertible = res(116, 903);
constexpr uint32_t kUnknownLocation = res(116, 989);

// ---- layouts ------------------------------------------------------------------------------------------------------------------
using ClockId = std::array<uint8_t, sizeof kSourceId>;
using LocationName = std::array<char, 0x24>;

struct TimePoint {
    int64_t seconds;
    ClockId clock;
};
static_assert(sizeof(TimePoint) == 0x18);

struct Context {
    int64_t offset;   // posix time - steady time
    TimePoint taken;
};
static_assert(sizeof(Context) == 0x20);

struct Snapshot {
    Context user, network;
    int64_t user_time, network_time;
    tz::CalendarTime user_calendar, network_calendar;
    tz::CalendarAdditionalInfo user_info, network_info;
    TimePoint steady;
    LocationName location;
    uint8_t auto_correction, type;
    uint8_t zero[2];
};
static_assert(sizeof(Snapshot) == 0xD0 && offsetof(Snapshot, user_calendar) == 0x50 && offsetof(Snapshot, steady) == 0x90);
static_assert(offsetof(Snapshot, location) == 0xA8 && offsetof(Snapshot, auto_correction) == 0xCC);

struct SnapshotRequest {   // of GetClockSnapshotFromSystemClockContext
    uint8_t type;
    uint8_t zero[7];
    Context user, network;
};
static_assert(sizeof(SnapshotRequest) == 0x48);

struct LocationUpdate {
    LocationName location;
    uint32_t zero;
    TimePoint updated;
};
static_assert(sizeof(LocationUpdate) == 0x40);

// ---- the page -----------------------------------------------------------------------------------------------------------------
struct SteadyBase {
    int64_t minus_raw_ns;
    ClockId clock;
};

template <typename T>
struct Block {
    uint32_t writes;
    T slot[2];   // slot[writes & 1] is the live one
};

struct Page {
    Block<SteadyBase> steady;
    Block<Context> user;
    Block<Context> network;
    Block<uint8_t> auto_correction;
    Block<Adjust> adjustment;
};
static_assert(offsetof(Page, steady.slot) == 0x008 && offsetof(Page, user) == 0x038 && offsetof(Page, user.slot) == 0x040);
static_assert(offsetof(Page, network) == 0x080 && offsetof(Page, network.slot) == 0x088);
static_assert(offsetof(Page, auto_correction) == 0x0C8 && offsetof(Page, auto_correction.slot) == 0x0CC);
static_assert(offsetof(Page, adjustment) == 0x0D0 && offsetof(Page, adjustment.slot) == 0x0D8 && sizeof(Page) == 0x148);
static_assert(sizeof(Page) <= kShmSize);

// The reader takes the count, the live slot and the count again, and starts over when the count moved. So a slot must be complete
// before its count shows, and the count of the previous write must show before this one touches the slot that was live until then:
// a barrier on each side of the slot. A release store of the count alone gives only the first on ARM.
template <typename T>
void publish(Block<T>& block, const T& value) {
    std::atomic_ref<uint32_t> writes(block.writes);
    const uint32_t next = writes.load(std::memory_order_relaxed) + 1;
    std::atomic_thread_fence(std::memory_order_release);
    std::memcpy(&block.slot[next & 1], &value, sizeof value);
    std::atomic_thread_fence(std::memory_order_release);
    writes.store(next, std::memory_order_relaxed);
}

// ---- clock values -------------------------------------------------------------------------------------------------------------
// The game may set a clock to any i64, so sums of clock values wrap: what it set is what it reads back.
int64_t sum(int64_t a, int64_t b) { return static_cast<int64_t>(static_cast<uint64_t>(a) + static_cast<uint64_t>(b)); }
int64_t difference(int64_t a, int64_t b) { return static_cast<int64_t>(static_cast<uint64_t>(a) - static_cast<uint64_t>(b)); }

// The clock model adds the steady clock's offsets up in i64 ns: 73 years each way leaves room for all of them.
int64_t bounded_offset(int64_t ns) { return std::clamp<int64_t>(ns, -(1ll << 61), 1ll << 61); }

TimePoint point_at(int64_t steady_seconds) { return {steady_seconds, std::to_array(kSourceId)}; }
bool is_ours(const Context& c) { return c.taken.clock == std::to_array(kSourceId); }

Context context_of(State& st, Clock clock, const Now& now) {
    return {difference(sum(now.host, delta_of(st, clock)), now.steady), point_at(now.steady)};
}

LocationName packed(const std::string& name) {
    LocationName out{};
    name.copy(out.data(), out.size() - 1);
    return out;
}

// ---- commands -----------------------------------------------------------------------------------------------------------------
enum Right : uint8_t { kAnyone = 0, kSetUserClock = 1, kSetNetworkClock = 2, kSetSteadyClock = 4, kSetZone = 8 };
enum class Clocks : bool { Keep, Change };

struct Object {
    uint8_t rights = kAnyone;
    Clock clock = Clock::User;   // of an ISystemClock
};

// One command being answered, with the clock model locked.
struct Call {
    State& st;
    const Object& self;
    ipc::Incoming& req;
    ipc::Outgoing& rsp;

    template <typename T>
    uint32_t reply(const T& value) {
        rsp.put(value);
        return 0;
    }
    uint32_t reply_handle(uint32_t handle) {
        rsp.copied.push_back(handle);
        return 0;
    }
};

struct Command {
    uint32_t id;
    const char* name;
    uint32_t (*answer)(Call&);
    uint8_t needs = kAnyone;
    Clocks clocks = Clocks::Keep;
};

uint32_t run(const Command& command, const Object& self, ipc::Incoming& req, ipc::Outgoing& rsp) {
    std::lock_guard<std::mutex> lock(mu());
    State& st = state_locked();
    if ((command.needs & self.rights) != command.needs) return kNoRight;
    Call call{st, self, req, rsp};
    const uint32_t result = command.answer(call);
    if (result == 0 && command.clocks == Clocks::Change) write_page(st);
    return result;
}

// `table` must be static: the handlers keep pointers into it.
template <size_t N>
std::shared_ptr<ipc::Service> make_object(const char* name, const Command (&table)[N], Object self) {
    return make_iface(name, [&](ipc::Service& service) {
        for (const Command& command : table)
            tcmd(service, command.id, command.name,
                 [&command, self](ipc::Incoming& req, ipc::Outgoing& rsp) { return run(command, self, req, rsp); });
    });
}

// ---- ISystemClock
uint32_t clock_time(Call& c) { return c.reply(sum(host_unix_now(), delta_of(c.st, c.self.clock))); }

uint32_t set_clock_time(Call& c) {
    delta_of(c.st, c.self.clock) = difference(c.req.read<int64_t>(0), host_unix_now());
    return 0;
}

uint32_t clock_context(Call& c) { return c.reply(context_of(c.st, c.self.clock, now_of(c.st))); }
uint32_t clock_event(Call& c) { return c.reply_handle(c.st.clock_event.new_handle()); }

// Setting a clock needs the right for that clock, so there is one table for each right.
template <Right kNeeded>
constexpr Command kSystemClock[] = {
    {0, "GetCurrentTime", clock_time},
    {1, "SetCurrentTime", set_clock_time, kNeeded, Clocks::Change},
    {2, "GetSystemClockContext", clock_context},
    {4, "GetOperationEventReadableHandle", clock_event},
};

// ---- ISteadyClock
constexpr Command kSteadyClock[] = {
    {0, "GetCurrentTimePoint", [](Call& c) { return c.reply(point_at(steady_secs(c.st))); }},
    {2, "GetTestOffset", [](Call& c) { return c.reply(c.st.test_ns); }},
    {3, "SetTestOffset",
     [](Call& c) -> uint32_t {
         c.st.test_ns = bounded_offset(c.req.read<int64_t>(0));
         return 0;
     },
     kSetSteadyClock, Clocks::Change},
    {100, "GetRtcValue", [](Call& c) { return c.reply(static_cast<uint64_t>(host_unix_now() - kRtcEpochUnix)); }},
    {101, "IsRtcResetDetected", [](Call& c) { return c.reply(uint8_t{0}); }},
    {102, "GetSetupResultValue", [](Call& c) { return c.reply(uint32_t{0}); }},
    {200, "GetInternalOffset", [](Call& c) { return c.reply(c.st.internal_ns); }},
};

// ---- ITimeZoneService
std::string asked_location(const Call& c) {
    const auto name = c.req.read<LocationName>(0);
    return str_of(name.data(), name.size());
}

uint32_t set_location(Call& c) {
    const std::string name = asked_location(c);
    if (!rule_for_name(c.st, name)) return kUnknownLocation;
    c.st.device_utc = name == "UTC";
    c.st.location_updated = steady_secs(c.st);
    return 0;
}

uint32_t list_locations(Call& c) {
    const std::vector<std::string> names = location_names(c.st);
    const ipc::GuestBuffer out = c.req.output(0);
    const size_t from = std::min<size_t>(c.req.read<uint32_t>(0), names.size());
    const size_t room = out.addr ? static_cast<size_t>(out.size / sizeof(LocationName)) : 0;
    const size_t count = std::min(names.size() - from, room);
    for (size_t i = 0; i < count; ++i) {
        const LocationName name = packed(names[from + i]);
        std::memcpy(buf_mut(out) + i * sizeof name, name.data(), sizeof name);
    }
    return c.reply(static_cast<uint32_t>(count));
}

uint32_t load_rule(Call& c) {
    const ipc::GuestBuffer out = c.req.output(0);
    if (out.size != tz::kRuleSize) return kRuleBufferSize;
    const std::vector<uint8_t>* rule = rule_for_name(c.st, asked_location(c));
    if (!rule) return kUnknownLocation;
    buf_write(out, rule->data(), rule->size());
    return 0;
}

uint32_t location_update(Call& c) {
    return c.reply(LocationUpdate{packed(device_name(c.st)), 0, point_at(c.st.location_updated)});
}

// Where a conversion takes its rule from. Null: the game sent no whole rule.
using RuleSource = const uint8_t* (*)(Call&);
const uint8_t* sent_rule(Call& c) {
    const ipc::GuestBuffer in = c.req.input(0);
    return in.size >= tz::kRuleSize ? buf_ptr(in) : nullptr;
}
const uint8_t* own_rule(Call& c) { return device_rule(c.st); }

template <RuleSource kRule>
uint32_t to_calendar_time(Call& c) {
    tz::CalendarTime calendar;
    tz::CalendarAdditionalInfo info;
    if (!tz::to_calendar(kRule(c), c.req.read<int64_t>(0), &calendar, &info)) return kNotConvertible;
    c.reply(calendar);
    return c.reply(info);
}

template <RuleSource kRule>
uint32_t to_posix_times(Call& c) {
    const uint8_t* rule = kRule(c);
    if (!rule) return kNotConvertible;
    int64_t times[2];
    const int count = tz::to_posix(rule, c.req.read<tz::CalendarTime>(0), times);
    buf_write(c.req.output(0), times, count * sizeof times[0]);
    return c.reply(static_cast<uint32_t>(count));
}

constexpr Command kTimeZone[] = {
    {0, "GetDeviceLocationName", [](Call& c) { return c.reply(packed(device_name(c.st))); }},
    {1, "SetDeviceLocationName", set_location, kSetZone},
    {2, "GetTotalLocationNameCount", [](Call& c) { return c.reply(static_cast<uint32_t>(location_names(c.st).size())); }},
    {3, "LoadLocationNameList", list_locations},
    {4, "LoadTimeZoneRule", load_rule},
    {5, "GetTimeZoneRuleVersion", [](Call& c) { return c.reply(std::array<uint8_t, 16>{}); }},
    {6, "GetDeviceLocationNameAndUpdatedTime", location_update},
    {20, "GetDeviceLocationNameOperationEventReadableHandle", [](Call& c) { return c.reply_handle(c.st.tz_event.new_handle()); }},
    {100, "ToCalendarTime", to_calendar_time<sent_rule>},
    {101, "ToCalendarTimeWithMyRule", to_calendar_time<own_rule>},
    {201, "ToPosixTime", to_posix_times<sent_rule>},
    {202, "ToPosixTimeWithMyRule", to_posix_times<own_rule>},
};

// ---- IStaticService
template <Clock kClock>
uint32_t open_clock(Call& c) {
    constexpr Right kNeeded = kClock == Clock::User || kClock == Clock::Local ? kSetUserClock : kSetNetworkClock;
    c.rsp.put_service(make_object("ISystemClock", kSystemClock<kNeeded>, {c.self.rights, kClock}));
    return 0;
}

uint32_t open_steady_clock(Call& c) {
    c.rsp.put_service(make_object("ISteadyClock", kSteadyClock, c.self));
    return 0;
}

uint32_t open_time_zone(Call& c) {
    c.rsp.put_service(make_object("ITimeZoneService", kTimeZone, c.self));
    return 0;
}

// Fills the snapshot in output buffer 0 for two contexts, at one reading of the steady clock.
uint32_t answer_snapshot(Call& c, const SnapshotRequest& asked, int64_t steady) {
    if (!is_ours(asked.user)) return kForeignClock;
    Snapshot shot{};
    shot.type = asked.type;
    shot.user = asked.user;
    shot.network = asked.network;
    shot.steady = point_at(steady);
    shot.user_time = sum(asked.user.offset, steady);
    shot.network_time = is_ours(asked.network) ? sum(asked.network.offset, steady) : 0;
    const uint8_t* rule = device_rule(c.st);
    tz::to_calendar(rule, shot.user_time, &shot.user_calendar, &shot.user_info);   // a time no calendar has leaves zeros
    tz::to_calendar(rule, shot.network_time, &shot.network_calendar, &shot.network_info);
    shot.location = packed(device_name(c.st));
    shot.auto_correction = c.st.auto_correction;
    buf_write(c.req.output(0), &shot, sizeof shot);
    return 0;
}

uint32_t snapshot_now(Call& c) {
    const Now now = now_of(c.st);
    const SnapshotRequest current{c.req.read<uint8_t>(0), {}, context_of(c.st, Clock::User, now), context_of(c.st, Clock::Network, now)};
    return answer_snapshot(c, current, now.steady);
}

// The arguments are read one by one: a message that ends early has zeros only for what it lacks.
uint32_t snapshot_of_contexts(Call& c) {
    const SnapshotRequest asked{c.req.read<uint8_t>(offsetof(SnapshotRequest, type)), {},
                                c.req.read<Context>(offsetof(SnapshotRequest, user)), c.req.read<Context>(offsetof(SnapshotRequest, network))};
    return answer_snapshot(c, asked, steady_secs(c.st));
}

constexpr Command kStatic[] = {
    {0, "GetStandardUserSystemClock", open_clock<Clock::User>},
    {1, "GetStandardNetworkSystemClock", open_clock<Clock::Network>},
    {2, "GetStandardSteadyClock", open_steady_clock},
    {3, "GetTimeZoneService", open_time_zone},
    {4, "GetStandardLocalSystemClock", open_clock<Clock::Local>},
    {5, "GetEphemeralNetworkSystemClock", open_clock<Clock::Ephemeral>},
    {20, "GetSharedMemoryNativeHandle", [](Call& c) { return c.reply_handle(c.st.shm ? c.st.shm->new_handle() : 0); }},
    {50, "SetStandardSteadyClockInternalOffset",
     [](Call& c) -> uint32_t {
         c.st.internal_ns = bounded_offset(c.req.read<int64_t>(0));
         return 0;
     },
     kSetSteadyClock, Clocks::Change},
    {100, "IsStandardUserSystemClockAutomaticCorrectionEnabled", [](Call& c) { return c.reply(uint8_t{c.st.auto_correction}); }},
    {101, "SetStandardUserSystemClockAutomaticCorrectionEnabled",
     [](Call& c) -> uint32_t {
         c.st.auto_correction = c.req.read<uint8_t>(0) != 0;
         return 0;
     },
     kSetUserClock, Clocks::Change},
    {400, "GetClockSnapshot", snapshot_now},
    {401, "GetClockSnapshotFromSystemClockContext", snapshot_of_contexts},
};

}  // namespace

// No slewing: multiplier 0, and the offset it moves toward is the one it has. Slower clocks: the offset falls from what it is now, without
// an end.
static Adjust adjustment_of(const State& s) {
    Adjust a{};
    a.clock_offset = s.slew_mult ? s.slew_from_ns : s.tick0_ns;
    a.base_offset = a.limit_offset = steady_minus_raw_ns(s);
    if (s.slew_mult) {
        a.base_offset += s.slew_ns - slew_now_ns(s);
        a.multiplier = s.slew_mult;
        a.divisor_log2 = kSlewLog2;
        a.limit_offset = INT64_MIN / 2;
    }
    std::memcpy(a.source, kSourceId, sizeof a.source);
    return a;
}

void write_rate(State& s) {
    uint8_t* const base = shm_base(s);
    if (base) publish(reinterpret_cast<Page*>(base)->adjustment, adjustment_of(s));
}

void write_page(State& s) {
    uint8_t* const base = shm_base(s);
    if (!base) return;
    Page& page = *reinterpret_cast<Page*>(base);
    const Now now = now_of(s);
    const int64_t minus_raw = steady_minus_raw_ns(s);

    publish(page.steady, SteadyBase{minus_raw, std::to_array(kSourceId)});
    publish(page.user, context_of(s, Clock::User, now));
    publish(page.network, context_of(s, Clock::Network, now));
    publish(page.auto_correction, uint8_t{s.auto_correction});
    publish(page.adjustment, adjustment_of(s));
}

}  // namespace timemodel

void register_time() {
    using namespace timemodel;
    static constexpr struct {
        const char* name;
        uint8_t rights;
    } kServices[] = {
        {"time:u", kAnyone},
        {"time:a", kSetUserClock | kSetZone},
        {"time:s", kSetNetworkClock},
        {"time:r", kSetSteadyClock},
    };
    for (const auto& service : kServices)
        add(service.name, [&service] { return make_object(service.name, kStatic, {service.rights}); });
}

}  // namespace nxrt::services
