// SPDX-License-Identifier: GPL-3.0-or-later
// World server: a watch on the game's event queue (modding-docs world-server/P7F-NOTES.md; coop-v2 HELD-EVENTS-RE.md). The queue has
// two lanes (layout::kEventQueue + lane * kQueueSlot), not one per player: the server runs every player's talk on lane 0 or 1 in that
// player's acting scope (talks), and a world event (an arrival scene, a story step, a drop) on whichever lane the game picks. The
// holds a co-op member suffered (flag bit 22 while a Link Play request is open, HELD-EVENTS-RE) cannot happen here: the server is
// never a visitor. What can still hold an event is the dispatcher's other tests (a running scene, a busy UI layer, the mode word),
// so this module logs, per lane, every queued record that has not started after kHeldSeconds (id, kind, mode, flag word, scene),
// again every kHeldSeconds while it waits, and when it starts or leaves; with the lane's runner state. Logs only (PROJECT.md 6.8):
// a held event on the server is settled from these lines.
// Game thread only.
#pragma once
#include <cstdint>

struct Ctx;

namespace nxrt::games::pkp::world::server::event_watch {

inline constexpr unsigned kScanFrames = 30;       // the queue is read once in this many game frames
inline constexpr double kHeldSeconds = 10.0;      // a record not started after this long is logged (and again each period)

void start(uint64_t base);
void stop();
void game_frame(::Ctx* c, bool stage_up);

}  // namespace nxrt::games::pkp::world::server::event_watch
