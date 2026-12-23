// SPDX-License-Identifier: GPL-3.0-or-later
// World server: the requests and quests as the server's game keeps them (modding-docs world-server/P6-NOTES.md P6b; coop-v2/
// REQUESTS-RE.md). Requests and quests are world state: the game's own code offers, accepts, tracks and completes them on the server
// (talks run there in the causer's acting scope, pkp_world_talks.h), and their records sit in the shared save regions, so every change
// reaches the clients as field deltas (pkp_world_regions.h). This module only watches and answers:
//   - every kWatchFrames game frames it compares the general request entries (one per chara), the unique request records (ids 1..200)
//     and the story quest words (ids 1..kQuestWordCount) with the last look and logs each change (who talked last is in the talks' log);
//   - the console's `requests` lists what is open now: general entries with a request today (active) and a state, unique records in
//     2..4 with the resident they are bound to, quests whose state is neither 0 nor done.
//   - P6c: the general requests' "met" checker (layout::kGeneralChecker, 3 <-> 4 from the bag count of the game's own player) runs only
//     inside a player's acting scope: its per-frame call from the request tick is skipped (the server's own bag is nobody's), and
//     check_in_scope() runs it for the acting player when an intent or a talk tick enters that player's scope (pkp_world_actions.h).
// Game thread for game_frame and check_in_scope; lines() reads guest memory only (main thread, a census for the operator).
#pragma once
#include <cstdint>
#include <string>
#include <vector>

#include "core/pkp_hook_set.h"

struct Ctx;

namespace nxrt::games::pkp::world::server::requests {

inline constexpr int kWatchFrames = 30;

void install(HookSet& hooks, uint64_t base);
// Inside the acting scope of `who`: the general requests' met checker for that player's bag (no-op until the game's own tick ran it
// once, which gives its manager).
void check_in_scope(::Ctx* c, const char* who);
void stop();
void game_frame(bool stage_up);
std::vector<std::string> lines();

}  // namespace nxrt::games::pkp::world::server::requests
