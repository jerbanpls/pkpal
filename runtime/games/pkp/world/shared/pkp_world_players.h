// SPDX-License-Identifier: GPL-3.0-or-later
// World server mode: the game's player manager as server and client use it (modding-docs world-server/gate0 G0.1, G0.2, G0.6). Game
// thread only (guest calls). PM slot = the index of a player in the player manager (0 = this process's own player); member index = the
// "net index" the game keys a player by (actor id 0x1000 | (member + 1)). On the server they are equal; a client's own player sits in
// PM slot 0 with the server's member index of that player.
#pragma once
#include <cstdint>
#include <vector>

struct Ctx;

namespace nxrt::games::pkp::world::players {

inline constexpr unsigned kSlots = 4;

uint64_t manager(uint64_t base);                       // PM, or 0 before the game made it
uint64_t in_slot(uint64_t base, unsigned pm_slot);     // the player object in that slot, or 0
// "A stage is up": PM slot 0 holds a player and the kind-2 table (residents) is not empty, or (an area with no residents) the stage
// loader has finished its entry (trip::loader_state()). Play mode's in_game never comes up with no GPU (G0.2-RUNTIME), so the world
// modules read this from the game instead.
bool world_up(uint64_t base);
bool position(uint64_t player, float out[4]);
unsigned member_index(uint64_t player);

// A player for another process's player in PM slot `pm_slot` (1..3), member index `member`: made (place 0, not local), its init mode
// cleared (else never drawn), its look built (`look`'s kLookBytes, or a random one when it has none), warped to `at`. 0 when the game
// made none (logged).
uint64_t spawn_remote(::Ctx* c, uint64_t base, unsigned pm_slot, unsigned member, const float at[4], const std::vector<uint8_t>& look);
// A player with no input (a remote body): position and heading written (kPlayerSetPosition + the vtable's SetHeading); it keeps them.
void set_transform(::Ctx* c, uint64_t base, uint64_t player, const float pos[3], float heading);
// Any player, also one with input (its movement controller follows the warp, G0.7): moved to pos at once.
void warp_to(::Ctx* c, uint64_t base, uint64_t player, const float pos[3]);
// The heading only (the vtable's SetHeading).
void set_heading(::Ctx* c, uint64_t player, float heading);
// The body's per-frame step (kSetMovementStep): what the player's animation reads as "moving this much this frame" (P3-NOTES).
void set_step(::Ctx* c, uint64_t base, uint64_t player, const float step[3]);
// In the air (body flags kBodyAirborne). False for a player with no body.
bool airborne(uint64_t player);
// Its look: the kLookBytes of the look record its appearance component reads (empty when unreadable), and the same bytes written
// there and loaded and built (kLookLoad(A, 0) + kLookApply). Records index = the component's kLookIndex.
std::vector<uint8_t> look(uint64_t base, uint64_t player);
bool set_look(::Ctx* c, uint64_t base, uint64_t player, const std::vector<uint8_t>& look);
// Removes the player in PM slot `pm_slot` (1..3).
void remove(::Ctx* c, uint64_t base, unsigned pm_slot);
// This process's own player (PM slot 0) made again with member index `member`, where it stood (G0.6: input, camera and HUD follow it).
// False when there is no own player (logged).
bool remake_own(::Ctx* c, uint64_t base, unsigned member);

}  // namespace nxrt::games::pkp::world::players
