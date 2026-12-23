// SPDX-License-Identifier: GPL-3.0-or-later
// World server: every cell the server's world changes, for every client (modding-docs world-server/P4-NOTES.md P4b). Every cell writer
// of the game (the cell writer, the part add and remove, the placed objects, growth at the daily reset, scripts) marks the cell it wrote
// through the dirty-cell mark (layout::kCellMark), whose entry runs on every process although its body works only on a Link Play host.
// An entry hook there (and one on the cell writer, layout::kCellWriter, as a second source) collects the cell words; once a game frame
// each marked cell is written out with the game's own cell serializer (world/shared/pkp_world_cells.h: block, upper bits and the
// anchored placed part) and, when its bytes differ from what clients last got for it, becomes a row of the next CellDelta. Marks before a
// stage is up (the stage's own load) are dropped (counted). Every row sent is kept per cell (the replay): a client that joins gets the
// whole replay after its snapshot, so a cell changed after the save it loaded still reaches it (apply compares, a cell it has is a no-op).
// #1268: a third source, the sweep (game_frame, one loaded chunk a frame against its last copy): a cell changed with no game mark
// (field grass drying to dry grass never marked) is marked too and logged, so writers that skip the mark reach every client anyway.
// Hooks: any thread (mutex); game_frame: the game thread; take / replay: the main thread.
#pragma once
#include <cstdint>

#include "core/pkp_hook_set.h"
#include "world/proto/pkp_world_proto.h"

struct Ctx;

namespace nxrt::games::pkp::world::server::dirty {

inline constexpr size_t kRowsPerFrame = 2048;   // a burst (a big growth pass) goes out over several frames

void install(HookSet& hooks, uint64_t base);
void stop();
void game_frame(::Ctx* c, bool stage_up);
bool take(proto::CellDelta* out);
proto::CellDelta replay();

}  // namespace nxrt::games::pkp::world::server::dirty
