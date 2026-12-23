// SPDX-License-Identifier: GPL-3.0-or-later
// World server: the world-state domains' writers, logged (modding-docs world-server/P7W-NOTES.md; layout::kWorldDomains). The server's
// game runs every one of them (habitats and homes, the dex, recipes; the histories, abilities and trainer level through the talks and
// quests); the clients get the result as field deltas (pkp_world_regions.h). These log hooks name each write as it happens, so a tester
// log shows who wrote what and from where (6.8):
//   habitats   the habitat / home recompute and the population batch (counted; the recompute's first runs and every 100th logged),
//              each m_Home write (chara, type, house, stage, the record before), each placed habitat's detection, a habitat found
//              (new or known), the "new habitat" scene the server queues (only the server sees it: the clients play no scene yet)
//   dex        each dex bit set (creature, bit, its caller) and the "registered" scene
//   recipes    each learn (id, new or known, quiet, its caller)
//   digests    one line of the domains' digests (pkp_world_domains.h) when they change, at most every 30 s, and at stop: a server
//              restart's first line equals the last one before it when the world kept them
// Hooks and game_frame on the game thread. Log lines rate-limited per hook (kLogFirst, then every kLogEvery-th).
#pragma once
#include <cstdint>

#include "core/pkp_hook_set.h"

namespace nxrt::games::pkp::world::server::domain_writers {

inline constexpr uint64_t kLogFirst = 200;
inline constexpr uint64_t kLogEvery = 100;

void install(HookSet& hooks, uint64_t base);
void stop();
void game_frame(bool stage_up, double now_s);

}  // namespace nxrt::games::pkp::world::server::domain_writers
