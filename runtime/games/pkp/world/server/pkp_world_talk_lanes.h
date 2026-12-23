// SPDX-License-Identifier: GPL-3.0-or-later
// World server: the lane-image swap that lets lane 1 run several talks at once (modding-docs world-server/P5-NOTES.md P5b; the state set
// from gate0/EVENT-LANES-RUNTIME.md 5). The game has two event lanes (runners, queue lanes, the message body's player slot, the camera
// slots, the press handler's slot cut); lane 0 is ticked by the game, lane 1 by the talks module. A lane-1 talk owns an image: runner 1
// (layout::kEventRunners + kRunnerSize, proto::kRunnerImage bytes, its tracks inside), queue lane 1 (kEventQueue + kQueueSlot,
// kQueueSlot bytes), the byte ER + kLaneImageByte and the lane's mode word (*(main + kEventModeWord) + kEventModeLane1). Each game frame
// the talks module loads a talk's image into lane 1 in place (the same addresses, so pointers inside stay valid), ticks it and saves it
// back, one talk after the other. The talker's body goes into PM slot 1 by its acting scope for each tick, not by the image.
//   idle       the image lane 1 holds before any talk of ours ran there, taken once; a new lane-1 talk starts on it.
// Costs two copies of about 140 KB per lane-1 talk per frame. Game thread only.
#pragma once
#include <cstdint>
#include <string>

namespace nxrt::games::pkp::world::server::talk_lanes {

inline constexpr unsigned kImages = 3;   // lane-1 talks at once (with lane 0's: one per player, four)

void start(uint64_t base);
void stop();
// Lane 1's present state taken as the idle image, once (false while the lanes are not up, or lane 1 is busy: not taken).
bool take_idle(std::string* why);
bool have_idle();
// Lane 1 <- the idle image / image `i`; image `i` <- lane 1. False when there is nothing to load or the lanes are not up.
bool load_idle();
bool load(unsigned i);
bool save(unsigned i);
void forget(unsigned i);
// What lane 1 holds now, for the logs: image i (0..kImages-1), kLoadedIdle (the idle image), kLoadedStale (an image whose talk ended:
// nothing ticks it) or kLoadedNone (nothing loaded by us yet).
inline constexpr int kLoadedIdle = -1, kLoadedStale = -2, kLoadedNone = -3;
int loaded();
const char* loaded_name();   // the same in words

}  // namespace nxrt::games::pkp::world::server::talk_lanes
