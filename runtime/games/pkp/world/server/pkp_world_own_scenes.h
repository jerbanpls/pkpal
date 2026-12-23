// SPDX-License-Identifier: GPL-3.0-or-later
// World server: the game's own scene events on the server's player (P7-NOTES.md). A first visit queues the area's arrival scene on lane 0
// (stage 2: event 601, scene 600, offered by content 2000). The headless server has nobody to watch it and no window answers it, so it
// would run forever, and its queue record (a scene in 1..2999) keeps the autosave gate 0x5ae060 shut: no arrival save, no autosave, no
// stop save. Lane 0's runner running a scene event that is not a talk of ours (talks::holds_lane0) gets the skip bit
// (layout::kRunnerSkip), which makes each remaining command finish at once, as for an orphaned talk. One that has not ended within
// kStopSeconds has its runner asked to stop (the state asked for set idle); both logged with the event, scene and time.
#pragma once
#include <cstdint>

namespace nxrt::games::pkp::world::server::own_scenes {

inline constexpr double kStopSeconds = 30.0;

void game_frame(uint64_t base);

}  // namespace nxrt::games::pkp::world::server::own_scenes
