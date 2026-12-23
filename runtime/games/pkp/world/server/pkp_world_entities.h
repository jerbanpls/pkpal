// SPDX-License-Identifier: GPL-3.0-or-later
// World server: what the server's stage looks like to a client (modding-docs world-server/PLAN.md 6.1, 6.3; P2C-NOTES.md). On the game
// thread, kSampleHz times a second while a stage is up, every kind-2 actor (resident, creature, NPC: key = its CharacterStatus index)
// and every seated player's body (key = member index = PM slot) is read: position, heading, and Walk when it moved more than
// kWalkUnitsPerS since the last sample (the motion the client shows, P2C-NOTES 1). A key that appears is a spawn (players: with the
// 12 look bytes of the record their appearance component reads), one that goes is a despawn. Once a second the world time (daytime,
// day, weather). The session layer takes it all on the main thread (take()) and sends it; current() is the full picture for a join.
// Counts per second and the first / last of each kind of change are logged.
#pragma once
#include <cstdint>
#include <vector>

#include "world/proto/pkp_world_proto.h"

struct Ctx;

namespace nxrt::games::pkp::world::server::entities {

inline constexpr double kSampleHz = 30.0;
inline constexpr float kWalkUnitsPerS = 20.0f;   // slower is Idle (creatures walk ~100-200 units/s, players 350)

struct Out {
    std::vector<proto::EntitySpawn> spawns;
    std::vector<proto::EntityDespawn> despawns;
    bool have_state = false;
    proto::EntityState state;   // every row (one part; the session layer cuts it per client)
    bool time_changed = false;
    proto::WorldTime time;
};

void start(uint64_t base);
void stop();
void game_frame(::Ctx* c, bool stage_up);
void seat(unsigned pm_slot, bool seated);   // main thread: whose body is streamed
// Main thread: a seated player's own animation state and air flag (from its Position). Its rows carry these, not its server body's (the
// server body has no input, and acting scopes run game code on it).
void report(unsigned pm_slot, const proto::Anim& a, bool airborne);
// Main thread: what changed since the last take (false: nothing new).
bool take(Out* out);
// Main thread: every entity alive now (spawns) and the time, for a client that just got its snapshot.
void current(std::vector<proto::EntitySpawn>* spawns, proto::WorldTime* time, bool* have_time);

}  // namespace nxrt::games::pkp::world::server::entities
