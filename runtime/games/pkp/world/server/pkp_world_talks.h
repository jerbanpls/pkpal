// SPDX-License-Identifier: GPL-3.0-or-later
// World server: talks run by the server (modding-docs world-server/PLAN.md 3.4, D8, D9; P5-NOTES.md P5a). A client's A press at a
// resident becomes a Talk intent (pkp_world_talk.h on the client); the server starts that talk with the game's own talk start
// (layout::kTalkStart, then the contents notice kTalkedNotice, as the press handler does) for the player's body on a free event lane and
// runs its event script there; the lane's message window is answered by talk_window (pkp_world_talk_window.h), whose every message,
// choice list and close goes exclusively to the speaking player (causer) as a Present.
// The causer's Answers release the window's waits. What the script changes (bag, money, cells) reaches clients through the actions'
// bag records and the dirty-cell deltas like any other server change.
//   places     kPlaces talks at once, one per seated player (P5-NOTES.md P5b 1): place 0 is lane 0 (ticked by the game; free when no
//              talk of ours holds it and its runner and queue are idle), places 1..3 are lane 1's images (pkp_world_talk_lanes.h): each
//              frame every lane-1 talk's image is loaded into lane 1, ticked and saved back. Lane 1's images are used first (the game's
//              own events on the server use lane 0). A talk with no free place waits in a queue (a Queued Present, its place), at
//              most kQueueSeconds (then an End). Each talk has its own window state (pkp_world_talk_window.h, by talk id).
//   acting     the talk start, the lane's queue dispatch (layout::kQueueDispatch) and its runner tick (layout::kRunnerTick) run inside the
//              causer's acting scope with its body in the lane's PM slot (lane 0: PM + 0x30, lane 1: PM + 0x38), through
//              actions::act. The game ticks lane 0 itself; lane 1 is ticked here once a game frame (offline the game never does).
//   script     every command the lane's dispatcher (layout::kScriptDispatch) runs is counted, and each new one is a Cue Present.
//   end        a talk is over once its lane was seen busy and is idle with nothing pending (End "done"); a talk whose lane never got busy
//              within kStartSeconds ended "never ran"; a start the game refused (the selector: out of reach, no talk) ends at once.
//   deadlines  a wait not answered within kAnswerSeconds gets its default answer (advance, or the list's cancel index), logged. A causer
//              that drops, is held or leaves orphans its talk: every wait gets its default answer at once and the runner's skip bit
//              (layout::kRunnerSkip) makes the remaining commands finish; a talk longer than kTalkSeconds is orphaned too. An orphan
//              that does not end within kOrphanSeconds has its runner asked to stop (the state asked for set idle), logged.
// Hooks and game_frame: the game thread. push / answer / seat / gone / take: the main thread (mutex).
#pragma once
#include <cstdint>
#include <string>
#include <vector>

#include "core/pkp_hook_set.h"
#include "world/proto/pkp_world_proto.h"

struct Ctx;

namespace nxrt::games::pkp::world::server::talks {

inline constexpr unsigned kPlaces = 4;   // talks at once: lane 0 + lane 1's three images
inline constexpr double kQueueSeconds = 60.0;
inline constexpr double kStartSeconds = 10.0;
inline constexpr double kAnswerSeconds = 120.0;
inline constexpr double kTalkSeconds = 600.0;
inline constexpr double kOrphanSeconds = 30.0;
// A server-run command that returned the same trace this long, with no window or UI wait open for the causer, is logged (once per
// kStallSeconds); after 2 * kStallSeconds the talk is orphaned (skip bit, its waits get defaults).
inline constexpr double kStallSeconds = 30.0;

struct Out {
    unsigned slot = 0;   // PM slot = the player it goes to
    proto::Present present;
};

void install(HookSet& hooks, uint64_t base);
void stop();
void push(unsigned slot, const proto::Intent& in);
void answer(unsigned slot, const proto::Answer& a);
void seat(unsigned slot, const std::string& who);
// The player's connection is gone (dropped and held, or left): its talk, if any, is orphaned; queued talks of it are dropped.
void gone(unsigned slot, const char* why);
std::vector<Out> take();
void game_frame(::Ctx* c, bool stage_up);
// Place 0 (lane 0) holds a talk of ours; the game thread only.
bool holds_lane0();
// One line per place and the queue, for the console's status.
std::vector<std::string> status_lines();

}  // namespace nxrt::games::pkp::world::server::talks
