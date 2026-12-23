// SPDX-License-Identifier: GPL-3.0-or-later
// World server: friendship per player (modding-docs world-server/P6-NOTES.md; re/R9-SLOTS.md section 5). The game keeps one live record
// per creature (save root + layout::kFriendOwn + chara * layout::kFriendSize); the world keeps each player's own per-player fields of it
// (proto::kFriendFields) in its player data (pkp_world_player_data.h). The acting scope (pkp_world_acting.h) swaps them:
//   swap_in   the world's fields of every creature are kept aside and the acting player's own written in (0s for a creature it never
//             met), so a talk, a gift or a request of that player reads and raises the player's own friendship.
//   swap_out  the fields the game left are the player's new own (a changed creature is stored and logged); the world's are written back,
//             and the island tally's aggregate is kept: a creature whose points the player raised above the world's gets those points
//             in the world's record (the Environment Level and every ambient reader see the highest friendship among the players).
// Outside any scope the records hold the world's fields. Game thread only.
#pragma once
#include <cstdint>
#include <vector>

#include "core/pkp_hook_set.h"

namespace nxrt::games::pkp::world::server::friends {

struct Saved {
    bool ok = false;
    unsigned slot = 0;
    std::vector<uint8_t> world;    // kFriendCount x kFriendBytes: the world's fields while the player's are in
    std::vector<uint8_t> player;   // what was written in (to see what the scope changed)
};
void swap_in(uint64_t base, unsigned slot, Saved* s);
void swap_out(uint64_t base, Saved& s);
// Log only: every friendship gain on the server (0x3a89fc) with the creature, the amount, its caller and whose fields are in (a gain
// outside any scope raises the world's own record, so the line says so).
void install(HookSet& hooks, uint64_t base);

}  // namespace nxrt::games::pkp::world::server::friends
