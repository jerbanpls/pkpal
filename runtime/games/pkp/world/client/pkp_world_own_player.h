// SPDX-License-Identifier: GPL-3.0-or-later
// World client: this player's own body (modding-docs world-server/gate0 G0.6-RUNTIME.md, G0.7-RUNTIME.md; P3-NOTES.md). A client's own
// player stays in PM slot 0 (input, camera and HUD follow slot 0) but carries the member index the server gave it (the welcome's slot),
// so its actor id is the one the server knows it by: once each stage is up and settled, slot 0 is made again with that member index
// where it stood. Member 0 (a 4th player, in the server's own body) is what the game made already.
// Then, once per session, the server's Place: the player is warped (0x275760, the only move a player with input keeps, G0.7) to where
// its record says it last stood, on the ground only (body flags airborne clear) and with no event running, and checked the frame after
// (then guarded, below); placed() goes true then
// (or at once when the server has no place for it), and the session layer marks its positions as placed from then on. Its look (the
// server's record of it: the hello's look, or the one the server's game gave its body) is applied to the own avatar after each remake.
// The remake (kDeletePlayer + kSpawnPlayer) leaves pad 0's router unbound (the delete deinits it and takes its listener nodes out
// of the pad listener list; the spawn binds nodes for pad 1 only): the stick still moves the player, no button acts. The frame after
// a remake binds it again the way its stage setup does (pkp_layout.h kPadRouter; P4-NOTES.md P4c). An entry hook on the player
// input component's update logs the pad bytes it sees (the button path evidence).
// on_place / on_look on the main thread; game_frame and the hook on the game thread.
#pragma once
#include <cstdint>
#include <vector>

#include "core/pkp_hook_set.h"
#include "world/proto/pkp_world_proto.h"

struct Ctx;

namespace nxrt::games::pkp::world::client::own_player {

inline constexpr double kSettleSeconds = 1.0;   // after the stage comes up, before slot 0 is made again
inline constexpr double kPlaceAfterSeconds = 1.0;   // after the remake, before the Place's warp
inline constexpr float kPlacedUnits = 200.0f;   // the frame after the warp the player stands this close to the place (the ground may snap y)
inline constexpr int kPlaceTries = 5;
// The stage-entry event (3737, a fade out and in) puts the player back on the save's spawn point: the warp waits while an event runs,
// and for kGuardSeconds after it held, a move of more than kTeleportUnits in one frame that leaves the place is the game moving the
// player: it is placed again (at most kGuardReplaces times; positions are not marked placed in between).
inline constexpr double kGuardSeconds = 30.0;
inline constexpr float kTeleportUnits = 300.0f;
inline constexpr int kGuardReplaces = 3;

void install(HookSet& hooks, uint64_t base);
void stop();
void on_place(const proto::Place& p);
void on_look(const std::vector<uint8_t>& look);
// P7: an area travel began: not placed, and no Place, until the new area's Place comes (main thread).
void on_travel();
bool placed();
void game_frame(::Ctx* c, bool stage_up, int member, bool event_running);   // member: the welcome's slot, -1 before the welcome

}  // namespace nxrt::games::pkp::world::client::own_player
