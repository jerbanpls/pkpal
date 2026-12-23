// SPDX-License-Identifier: GPL-3.0-or-later
// World server: the join snapshot and the world save (modding-docs world-server/gate0 G0.3-RUNTIME.md). The server's world is the
// game's own save in the world folder, so one mechanism does both: the game's autosave is asked now (world-dirty byte set, then the
// autosave's "now" call on its machine), and while it runs every write to the save's G00 files is captured through the runtime's save
// write tap (nxrt/services_api.h). The autosave writes CMNDAT, the current stage's STGDAT and SCSHDAT, one whole write each from offset
// 0 and no truncation, so the captured bytes are exactly the files (their write lengths, never the disk sizes). When the autosave is back
// at idle the files are packed (zlib, on a worker thread: the game's main loop never waits for it) into a Snapshot body.
//
// Threads: ask() and take() on the main thread (the server's frame), game_frame() on the game thread, the tap on the save writer's.
#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "world/proto/pkp_world_proto.h"

struct Ctx;

namespace nxrt::games::pkp::world::server::snapshot {

void start(uint64_t base);   // sets the write tap
void stop();                 // clears it

// Asks for a world save now (`why` is logged: "join of X", "console save"). Asks while one is pending or running share it.
void ask(const std::string& why);
bool busy();   // asked and not finished

struct Result {
    bool ok = false;
    std::string why;                                    // !ok: what went wrong
    uint32_t id = 0;
    uint32_t gen = 0;                                   // the ask the save answered (regions::baseline was taken there, P6a)
    std::shared_ptr<const std::vector<uint8_t>> body;   // the Snapshot message body (ok)
    proto::SnapshotSizes sizes;
    std::vector<std::pair<std::string, size_t>> files;  // path, bytes
    double save_s = 0;                                  // ask -> autosave idle
};
// A finished save since the last call: true with *out.
bool take(Result* out);

void game_frame(::Ctx* c, uint64_t tick);

}  // namespace nxrt::games::pkp::world::server::snapshot
