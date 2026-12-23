// SPDX-License-Identifier: GPL-3.0-or-later
// World server: the creatures that follow players (modding-docs world-server/P7F-NOTES.md; coop-v2/HOUSES-FOLLOW-RE.md D,
// wave-1127/RIDGES-RE.md 5). Offline the game has ONE party: the local player's lists in the party manager (invite list, all list,
// story list) and, per creature, its party block (actor part + layout::kFollowBlock: + kFollowLeader the leader's actor id) and the
// saved follow row (save root + layout::kFollowRows, byte kFollowRowOn). Its invite 0x657a20 takes only a leader whose player is
// this process's own (0x658fc0: vt+0x200), and its area move carries the followers to the stage start's own player (0x6571a0 from
// 0xb4240, leader = PM slot 0). The server's own player is nobody's, so this module keeps who leads whom itself (PROJECT.md 6.7):
//   record   per player UUID, the data ids of the creatures that follow that player: world-server/followers.txt (atomic, text),
//            loaded at start, written on change. A creature has one leader; a newer leader takes it.
//   watch    every kScanFrames, every resident's leader id (+ the follow row byte) read and compared; a change is logged and, for a
//            seated player's body, recorded. A leave by the game (0x659588, not ours) takes the creature out of the record.
//   carry    when the stage goes down, the seated players' followers are written into the game's own carry table
//            (layout::kFollowCarry), so the arrival spawns them beside the server's own player as it does solo.
//   restore  every kScanFrames with the stage up: each seated player's recorded creatures that are here and do not follow that
//            player's body are made to: the server's own player is their first leader (the game's invite), then the party block's
//            leader id points at the player's body (the follow walk reads it); one far away is set beside the player. That one
//            rule covers an area move (the carry gave them to PM slot 0), a server restart and a rejoin. A creature not in this area
//            waits in its own area.
//   release  a player who leaves or drops: every creature that follows its body leaves it (the game's leave 0x2a1dc0, run with
//            the server's own player as the leader); the record is kept, so the creature follows the player again after a rejoin
//            (as a reload keeps a solo player's follower).
// Console (rig aid): `follow <chara> <slot>`, `unfollow <chara>`, `followers`.
// seat / unseat / release / command on the main thread; install, game_frame and the hooks on the game thread.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

#include "core/pkp_hook_set.h"

struct Ctx;

namespace nxrt::games::pkp::world::server::followers {

inline constexpr unsigned kScanFrames = 30;      // the watch and the restore run once in this many game frames (1 s at 30/s)
inline constexpr unsigned kRestoreTries = 5;     // a recorded creature that will not follow after this many tries is given up (logged)
inline constexpr double kSettleSeconds = 4.0;    // after the stage comes up (an area move, a boot), the carry and the bodies settle

void install(HookSet& hooks, uint64_t base);
void stop();
void seat(unsigned slot, const std::string& uuid, const std::string& who);
void unseat(unsigned slot, const std::string& why);    // a clean leave or a held slot running out: released, seat forgotten
void release(unsigned slot, const std::string& why);   // a drop (the slot is held): released, the seat kept for the rejoin
// Console: `follow <chara> <slot>`, `unfollow <chara>`, `followers`; the answer line.
// Main thread: a client's own follow call (proto::IntentType::Follow): resident `chara` follows slot `slot`'s body from the next game
// frame (the same attach as the console's; the watch then records it for that player).
void call(unsigned slot, uint16_t chara, uint16_t client_actor);
std::string command(const std::string& cmd, const std::string& arg);
std::vector<std::string> status_lines();
void game_frame(::Ctx* c, bool stage_up);

}  // namespace nxrt::games::pkp::world::server::followers
