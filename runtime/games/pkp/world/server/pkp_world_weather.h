// SPDX-License-Identifier: GPL-3.0-or-later
// World server: the operator's weather (console `weather <id> [lock]`; modding-docs environment/ENVIRONMENT-RE.md, world-server/
// P7W-NOTES.md). The world's weather is the server's: its game rolls it (every 1800 s of game time) and every client shows the server's
// (the WorldTime message, pkp_world_entities.h; a client's own roll is cut, pkp_world_logic_off.h). set() asks the game thread to set
// it with the game's own setter (layout::kSetWeather(W, id, lock, 0 delay, -1 duration): the id at once; lock 1 stops the re-roll until
// a script clears it). The change reaches the clients like a rolled one; the next autosave keeps it.
// set() on any thread; game_frame() on the game thread.
#pragma once
#include <cstdint>
#include <string>

struct Ctx;

namespace nxrt::games::pkp::world::server::weather {

inline constexpr unsigned kMaxId = 4;   // ids 1..4 (table slot 0x240)

void start(uint64_t base);
void stop();
// A line for the console.
std::string set(unsigned id, bool lock);
void game_frame(::Ctx* c, bool stage_up);

}  // namespace nxrt::games::pkp::world::server::weather
