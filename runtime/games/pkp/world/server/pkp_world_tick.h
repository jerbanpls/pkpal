// SPDX-License-Identifier: GPL-3.0-or-later
// World server: the sim tick (modding-docs world-server/PLAN.md D1, gate0 G0.2-RUNTIME.md). Boot and area loads are tick bound, so they
// run uncapped (the frame limiter's target 0); while a stage is up the game is paced to the server tick (30/s: the game's step is dt*60
// clamped to 3, so 20/s would sit on the clamp). The pace is play mode's frame limiter, set from the game thread at each change.
#pragma once
#include <cstdint>

namespace nxrt::games::pkp::world::server::tick {

inline constexpr int kTickHz = 30;

void start(uint64_t base);   // uncapped until the stage is up
void stop();                 // the limiter back to what it was
void game_frame(bool stage_up);   // stage_up: players::world_up this frame

}  // namespace nxrt::games::pkp::world::server::tick
