// SPDX-License-Identifier: GPL-3.0-or-later
// World client: the server's stage on this client (modding-docs world-server/PLAN.md 6.3, 6.4; P2C-NOTES.md). The session layer hands
// in what the server sent (main thread); the game frame applies it once the client's own logic is off (logic_off::on()):
//   residents  every kind-2 actor the server streams is found here by its CharacterStatus index and put, every frame, where the server
//              had it kDelaySeconds ago (linear between the two states around that time; pure presentation). The game animates a
//              resident from that per-frame movement (walk while it moves, idle when it stands: P2C-NOTES 1), so nothing else is
//              written. A key with no actor here (the server spawned it after this client's snapshot) is made through the game's spawn
//              path from the server's record (world/shared/pkp_world_residents.h); a despawn removes the actor through the game's
//              removal, and a local resident the server has not had for 10 s is removed the same way. All logged.
//   players    every other seated player is a body in a free PM slot (member k -> PM slot k; the server's own body, member 0, goes to
//              the PM slot this client's member index left free), made with the server's look and driven the same way; removed on a
//              despawn, made again after an area load.
//   time       the server's daytime is written with the clock held (logic off) and the time zone refreshed, so night shows; the
//              weather is set when it differs.
// The own player's position and heading are read every frame for the session layer to send (D1: the client walks its own avatar).
#pragma once
#include <cstdint>

#include "world/proto/pkp_world_proto.h"

struct Ctx;

namespace nxrt::games::pkp::world::client::replica {

inline constexpr double kDelaySeconds = 0.05;   // interpolation buffer (1.5 samples at 30/s)

void start(uint64_t base);
void stop();
// Main thread: what came from the server (now_s: arrival).
void on_spawn(const proto::EntitySpawn& s);
void on_despawn(const proto::EntityDespawn& d);
void on_state(const proto::EntityState& s, double now_s);
void on_time(const proto::WorldTime& t);
// P7: an area travel began (held: the old area's entities are dropped and nothing is driven) or is over (the new area's stream is in).
void on_travel(bool held);
// Game thread. member: this client's member index (the welcome's slot), -1 before it.
void game_frame(::Ctx* c, bool stage_up, bool logic_off, int member);
// Main thread: the own player's newest position and whether it is in the air (false before the stage is up).
bool own_position(float pos[3], float* heading, bool* airborne, proto::Anim* anim);
// H13: sorted alive (kind, key, actor_id) snapshot and wholesale replace for EntityState digest/resync.
struct EntitySummary {
    proto::EntityKind kind = proto::EntityKind::Resident;
    uint16_t key = 0;
    uint16_t actor_id = 0;
};
void alive_summary(std::vector<EntitySummary>* out);
void replace_entities(const std::vector<proto::EntitySpawn>& spawns);

}  // namespace nxrt::games::pkp::world::client::replica
