// SPDX-License-Identifier: GPL-3.0-or-later
// World server: the players' bodies in the server's game (modding-docs world-server/gate0 G0.1-RUNTIME.md; P3-NOTES.md). A player seated in
// PM slot 1..3 gets a player made in that slot with member index = the slot (spawn, init mode cleared, the player's look from its record,
// placed where its record says, else beside slot 0); a freed seat's player is removed. PM slot 0 is the server's own body: a 4th player
// takes it as it is (its look set to the player's, warped to the record's place) and it stays as an idle body when that player leaves
// (no spawn, no removal). Every area load wipes slots 1..3 (0x288480, G0.1-STATIC 2), so seated slots are made again each time the stage
// comes up (logged as a respawn). Each seated slot's UUID is written into the stage save's member UUID table (layout::kSlotUuids, R9 S11)
// when the stage is up.
// seat() on the main thread (the session layer), game_frame() on the game thread.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

struct Ctx;

namespace nxrt::games::pkp::world::server::bodies {

struct Seating {
    std::string who;             // for the logs
    std::string uuid;            // 32 hex digits
    std::vector<uint8_t> look;   // empty: the game's random look (the session layer then records the one the body got)
    bool has_pos = false;        // the player's last position (record): the body starts there
    float pos[3] = {};
    float heading = 0;
};
void start(uint64_t base);
void stop();
void seat(unsigned pm_slot, const Seating& s);   // a player sits in pm_slot (a rejoin of a held slot: the body is kept as it is)
void unseat(unsigned pm_slot, const std::string& who);
// The player's own position (D1: the client walks its avatar and sends it 20/s), main thread. Applied on the game thread: slots 1..3
// by SetPosition + SetHeading every frame (a body made for a remote player has no input, G0.6); slot 0 (the server's own body, which
// has a movement controller that undoes SetPosition, G0.7) by the warp when the position moved more than kWarpUnits, then SetHeading.
inline constexpr float kWarpUnits = 1.0f;
void drive(unsigned pm_slot, const float pos[3], float heading);
// P7: an area travel began: every body's target and every seating's place are forgotten (main thread).
void on_travel();
// H12: true on the game thread once `pm_slot`'s body is ready to be sampled by entities (for slot 0: after seat_slot0
// has applied the 4th player's look and UUID for the current stage load; for 1..3: once spawned).
bool ready(unsigned pm_slot);
// H12: true while a player is seated in PM slot 0 (thread-safe, for server-logic write logging).
bool slot0_seated();
void game_frame(::Ctx* c, bool stage_up);   // stage_up: players::world_up this frame

}  // namespace nxrt::games::pkp::world::server::bodies
