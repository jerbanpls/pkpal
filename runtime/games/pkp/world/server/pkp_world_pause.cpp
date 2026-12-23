// SPDX-License-Identifier: GPL-3.0-or-later
// World server: pause-when-empty (pkp_world_pause.h).
#include "world/server/pkp_world_pause.h"

#include <atomic>
#include <chrono>

#include "core/pkp_guest.h"
#include "core/pkp_hook_set.h"
#include "core/pkp_layout.h"
#include "nxrt/log.h"
#include "nxrt/services_api.h"
#include "world/proto/pkp_world_proto.h"

namespace nxrt::games::pkp::world::server::pause {
namespace {

using proto::kTag;
namespace L = layout;
namespace tt = nxrt::services::timetravel;

constexpr uint64_t kGuestFloor = 0x1000000000ull;   // below: not a guest heap pointer
constexpr double kSettleSeconds = 5.0;              // let stage boot and initial clock sync settle before pausing
constexpr double kCountLogSeconds = 60.0;

uint64_t g_base = 0;
uint64_t g_res_vt = 0;
bool g_enabled = false;
std::atomic<int> g_players{0};
std::atomic<bool> g_paused{false};
std::atomic<uint64_t> g_skip_ai{0}, g_skip_pop{0}, g_skip_res{0}, g_skip_cm{0}, g_pass_cm{0}, g_pass_ev{0};

bool g_up = false;
double g_up_s = 0;
double g_log_s = 0;
int g_clock_was = -1;
int64_t g_pause_real = 0;
int64_t g_pause_offset = 0;
float g_pause_daytime = 0.0f;
uint16_t g_pause_year = 0;
uint8_t g_pause_month = 0;
uint8_t g_pause_day = 0;
uint64_t g_clock_fixes = 0;

double now_s() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

uint64_t save_root() {
    if (!g_base) return 0;
    const uint64_t r = guest::rd<uint64_t>(g_base + L::kSaveRoot);
    return guest::ok(r, L::kDaytime + 8) ? r : 0;
}

bool event_running() {
    if (!g_base) return false;
    const uint64_t r = guest::deref(g_base + L::kEventRunners);
    if (!guest::ok(r, 2 * L::kRunnerSize)) return false;
    for (uint64_t s = 0; s < 2; ++s)
        if (guest::rd<uint32_t>(r + s * L::kRunnerSize + L::kRunnerNow) < 9) return true;
    return false;
}

int on_ai_tick(::Ctx*, uint64_t, void*) {
    if (!g_paused.load(std::memory_order_relaxed)) return 0;
    if (event_running()) {
        g_pass_ev.fetch_add(1, std::memory_order_relaxed);
        return 0;
    }
    g_skip_ai.fetch_add(1, std::memory_order_relaxed);
    return 1;
}

int on_population(::Ctx*, uint64_t, void*) {
    if (!g_paused.load(std::memory_order_relaxed)) return 0;
    if (event_running()) return 0;
    g_skip_pop.fetch_add(1, std::memory_order_relaxed);
    return 1;
}

int on_resident_update(::Ctx* c, uint64_t, void*) {
    if (!g_paused.load(std::memory_order_relaxed)) return 0;
    const uint64_t a = c->x[0];
    if (a < kGuestFloor || guest::rd<uint64_t>(a) != g_res_vt) return 0;
    if (event_running()) return 0;
    g_skip_res.fetch_add(1, std::memory_order_relaxed);
    return 1;
}

int on_cm_frame(::Ctx* c, uint64_t, void*) {
    if (!g_paused.load(std::memory_order_relaxed)) return 0;
    const uint64_t cm = c->x[0];
    if (guest::ok(cm + L::kComfortPassBusy, 1) && guest::rd<uint8_t>(cm + L::kComfortPassBusy)) {
        g_pass_cm.fetch_add(1, std::memory_order_relaxed);
        return 0;
    }
    if (event_running()) return 0;
    g_skip_cm.fetch_add(1, std::memory_order_relaxed);
    return 1;
}

void hold_clock(uint64_t r) {
    const uint8_t cur = guest::rd<uint8_t>(r + L::kClockState);
    if (cur == L::kClockFastForward) return;
    if (g_clock_was < 0) g_clock_was = cur;
    guest::wr<uint8_t>(r + L::kClockState, L::kClockFastForward);
    ++g_clock_fixes;
    if (g_clock_fixes <= 5 || g_clock_fixes % 1000 == 0)
        NXLOG_I(kTag, "pause: clock state re-held %u -> %u (set %llu times)", static_cast<unsigned>(cur),
                static_cast<unsigned>(L::kClockFastForward), static_cast<unsigned long long>(g_clock_fixes));
}

void enter_pause(uint64_t r, double t) {
    const uint8_t cur = guest::rd<uint8_t>(r + L::kClockState);
    g_clock_was = (cur == L::kClockFastForward) ? 0 : static_cast<int>(cur);
    guest::wr<uint8_t>(r + L::kClockState, L::kClockFastForward);
    g_pause_real = tt::real_now();
    g_pause_offset = tt::offset();
    g_pause_daytime = guest::rd<float>(r + L::kDaytime);
    g_pause_year = guest::rd<uint16_t>(r + L::kDaytime + 4);
    g_pause_month = guest::rd<uint8_t>(r + L::kDaytime + 6);
    g_pause_day = guest::rd<uint8_t>(r + L::kDaytime + 7);
    g_log_s = t;
    g_paused.store(true, std::memory_order_release);
    NXLOG_I(kTag,
            "pause: world PAUSED (0 players; %04u-%02u-%02u daytime %.2f s, clock_state %u -> %u, host_utc %lld, tt_offset %+lld s)",
            static_cast<unsigned>(g_pause_year), static_cast<unsigned>(g_pause_month), static_cast<unsigned>(g_pause_day),
            g_pause_daytime, static_cast<unsigned>(cur), static_cast<unsigned>(L::kClockFastForward),
            static_cast<long long>(g_pause_real), static_cast<long long>(g_pause_offset));
}

void leave_pause(uint64_t r, const char* why) {
    const int64_t now_utc = tt::real_now();
    const int64_t elapsed = now_utc - g_pause_real;
    if (elapsed > 0) {
        // Shift the user clock back by the paused wall-clock span BEFORE restoring kClockState so f_71001f9140 sees ~0 elapsed real
        // seconds and does not advance m_daytime, roll over days (0x1fa6e4 / 0x1facd4), or trigger the 600 s catch-up (0x464b00).
        tt::set_offset(g_pause_offset - elapsed);
    }
    if (r) {
        const uint8_t restore = (g_clock_was >= 0 && g_clock_was != L::kClockFastForward) ? static_cast<uint8_t>(g_clock_was) : 0;
        guest::wr<uint8_t>(r + L::kClockState, restore);
    }
    g_paused.store(false, std::memory_order_release);
    const float dt_now = r ? guest::rd<float>(r + L::kDaytime) : g_pause_daytime;
    const uint16_t y_now = r ? guest::rd<uint16_t>(r + L::kDaytime + 4) : g_pause_year;
    const uint8_t mo_now = r ? guest::rd<uint8_t>(r + L::kDaytime + 6) : g_pause_month;
    const uint8_t d_now = r ? guest::rd<uint8_t>(r + L::kDaytime + 7) : g_pause_day;
    NXLOG_I(kTag,
            "pause: world RESUMED (%s; paused %lld s, tt_offset %+lld -> %+lld s, date %04u-%02u-%02u daytime %.2f s [was %.2f s], "
            "skipped ai=%llu pop=%llu res=%llu cm=%llu)",
            why, static_cast<long long>(elapsed), static_cast<long long>(g_pause_offset), static_cast<long long>(tt::offset()),
            static_cast<unsigned>(y_now), static_cast<unsigned>(mo_now), static_cast<unsigned>(d_now), dt_now, g_pause_daytime,
            static_cast<unsigned long long>(g_skip_ai.load()), static_cast<unsigned long long>(g_skip_pop.load()),
            static_cast<unsigned long long>(g_skip_res.load()), static_cast<unsigned long long>(g_skip_cm.load()));
    g_clock_was = -1;
}

}  // namespace

void install(HookSet& hooks, uint64_t main_base, bool enabled) {
    g_base = main_base;
    g_res_vt = main_base + L::kResidentVtable;
    g_enabled = enabled;
    g_players.store(0, std::memory_order_relaxed);
    g_paused.store(false, std::memory_order_relaxed);
    g_up = false;
    g_up_s = 0;
    g_log_s = 0;
    g_clock_was = -1;
    g_clock_fixes = 0;
    g_skip_ai = g_skip_pop = g_skip_res = g_skip_cm = g_pass_cm = g_pass_ev = 0;
    if (!enabled) {
        NXLOG_I(kTag, "pause: world_pause_when_empty = false (world keeps ticking when empty)");
        return;
    }
    hooks.add_entry(main_base + L::kCreatureAiTick, &on_ai_tick);
    hooks.add_entry(main_base + L::kPopulationDriver, &on_population);
    hooks.add_entry(main_base + L::kResidentUpdate, &on_resident_update);
    hooks.add_entry(main_base + L::kCharacterManagerFrame, &on_cm_frame);
    NXLOG_I(kTag, "pause: world_pause_when_empty = true (hooks on AI tick, population, residents, CM; pauses %.0f s after stage up when empty)",
            kSettleSeconds);
}

void set_players(int count) { g_players.store(count, std::memory_order_relaxed); }

void game_frame(bool stage_up) {
    if (!g_enabled || !g_base) return;
    const double t = now_s();
    if (stage_up != g_up) {
        g_up = stage_up;
        if (stage_up) {
            g_up_s = t;
        } else if (g_paused.load(std::memory_order_relaxed)) {
            leave_pause(save_root(), "stage down");
            return;
        }
    }
    if (!stage_up) return;

    const int n = g_players.load(std::memory_order_relaxed);
    const bool is_paused = g_paused.load(std::memory_order_relaxed);
    const uint64_t r = save_root();
    if (!r) return;

    if (!is_paused) {
        if (n == 0 && (t - g_up_s) >= kSettleSeconds && !event_running()) enter_pause(r, t);
        return;
    }

    if (n > 0) {
        leave_pause(r, "player connected");
        return;
    }

    hold_clock(r);
    if (t - g_log_s >= kCountLogSeconds) {
        g_log_s = t;
        NXLOG_I(kTag, "pause: still paused (%lld s elapsed, daytime %.2f s, skipped ai=%llu pop=%llu res=%llu cm=%llu)",
                static_cast<long long>(tt::real_now() - g_pause_real), guest::rd<float>(r + L::kDaytime),
                static_cast<unsigned long long>(g_skip_ai.load()), static_cast<unsigned long long>(g_skip_pop.load()),
                static_cast<unsigned long long>(g_skip_res.load()), static_cast<unsigned long long>(g_skip_cm.load()));
    }
}

void stop() {
    if (g_paused.load(std::memory_order_relaxed)) leave_pause(save_root(), "server stop");
    g_enabled = false;
    g_base = 0;
}

bool paused() { return g_paused.load(std::memory_order_relaxed); }

}  // namespace nxrt::games::pkp::world::server::pause
