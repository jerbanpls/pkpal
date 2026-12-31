// SPDX-License-Identifier: GPL-3.0-or-later
// Longer days ([pkp] day_length): the in-game day lasts up to 3 times as long. 100 is the game's own day.
//
// How the game keeps its time of day (main 3.0.0, static reading):
//  * It never counts the time itself. Each frame the clock function (about 0x20fb00..0x210124) builds a calendar from nn::time
//    (0x126f154: StandardNetworkSystemClock::GetCurrentTime, StandardUserSystemClock as the fallback, then ToCalendarTime), takes
//    the difference to the game's saved date and time (0x12711f0, call at 0x20fdc0) and adds it to the seconds of the day at
//    Root + 0x1400b04 (0x20ffd8); whole days crossed go to the day counter Root + 0x1400b00 (0x2110d8, call at 0x21000c). A
//    difference below zero (clock set back) puts the calendar time there directly (0x20fdd0..0x20fdec). A step of more than
//    600 s takes the game's "time skipped" branch (0x20fecc..0x20ff0c). No tick or frame time is mixed in.
//  * So slower clocks (services::timetravel::set_rate) slow everything that follows the game's time: sky, day counter, building
//    timers, all alike. The game sees one-second steps forward, just fewer of them: no jump, no step back.
//
// Nothing is written in the game's memory. Back to 100 (the row, the title, Link Play) the clock keeps the time it reached: the
// difference to the host stays as the Time tab's travel, whose "Back to real time" catches up. Link Play: every player must share one
// clock, so normal speed there. Not kept over a restart: the clock then catches up with the host, forward, as after time away.
#include "mods/pkp_day_length.h"
#include "core/pkp_guest.h"
#include "core/pkp_layout.h"
#include "core/pkp_settings.h"

#include "nxrt/log.h"
#include "nxrt/services_api.h"

namespace nxrt::games::pkp::day_length {
namespace {

constexpr const char* kTag = "pkp";
constexpr uint64_t kGameMgrPermissions = 0xac;   // game manager (layout::kGameState): 0 at the title, as the cheats

uint64_t g_base;

void game_frame(::Ctx* c) {
    namespace tt = services::timetravel;
    static uint32_t now = 100;   // as set here last
    const int setting = settings::live_int(settings::Key::DayLength);
    if (setting <= 100 && now == 100) return;
    const uint64_t mgr = guest::deref(g_base + layout::kGameState);
    uint32_t permissions = 0;
    uint8_t session = 1;
    const bool in_world = mgr && guest::read(mgr + kGameMgrPermissions, permissions) && permissions;
    // Link Play: bit 0 only, as the game's IsOnline reads it (other bits are set in single player; see pkp_walk_speed.cpp).
    const bool online = !in_world || !guest::read(mgr + layout::kStateSession, session) || (session & 1) ||
                        (guest::call(c, g_base + layout::kIsOnline, 0) & 1);
    const uint32_t want = wanted(setting, in_world, online);
    if (want == now) return;
    tt::set_rate(now = want);
    NXLOG_I(kTag, "longer days: a day now lasts %u%% (setting %d, %s)", want, setting, !in_world ? "no world" : online ? "Link Play" : "in a world");
}

void install(const FeatureInstall& in) { g_base = in.base; }

}  // namespace

const Feature kDayLengthFeature = {.name = "day_length", .install = &install, .game_frame = &game_frame};

}  // namespace nxrt::games::pkp::day_length
