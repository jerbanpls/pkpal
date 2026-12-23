// SPDX-License-Identifier: GPL-3.0-or-later
// World server: proper single-player save import (modding-docs world-server/PLAN.md section 3.5, D6; re/R9-SLOTS.md).
// Cuts the importing player's personal singletons out of the world save into their own player record (world-server/players.txt) and
// player data (world-server/player-data.txt):
//   - bag (R+0x13d5150, 130 slots) and money (R+0x7416ac) -> player record; world singleton cleared so other joiners get an empty bag
//   - the save owner's look and name -> player record
//   - friendship per-player fields (R+kFriendOwn + chara*kFriendSize) for every creature with non-zero fields or matching parent UUID (+8)
// Runs automatically once when a fresh world folder (no world-server/players.txt yet) finishes loading its stage, or on demand via the
// console `import [uuid]` command.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace nxrt::games::pkp::world::server::world_import {

void start(uint64_t base, const std::string& configured_uuid);
void stop();

// Console `import [uuid]`: schedules an import on the next game frame with the world up.
std::string request(const std::string& uuid_override);

// Game thread: runs automatic first-boot import (when players.txt is absent) or a console-requested import.
void game_frame(bool world_up, double now_s);

// Console notes produced by completed imports; emptied.
std::vector<std::string> take_notes();

}  // namespace nxrt::games::pkp::world::server::world_import
