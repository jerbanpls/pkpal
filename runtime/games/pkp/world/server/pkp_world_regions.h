// SPDX-License-Identifier: GPL-3.0-or-later
// World server: the shared save regions to every client (modding-docs world-server/P6-NOTES.md; PLAN.md sections 6, 14). What the
// world shares (story and quest flags, requests, recipes and the item and dex histories, abilities, challenges, the shop's stock, the
// placement records, the containers: layout::kSharedRegions) lives in fixed regions of the save root; the server's game changes them
// (intents, talks, its own ticks), and every change goes to every client as a FieldDelta.
//   scan       every kScanFrames game frames the regions are compared with a shadow copy; the changed bytes become runs (gaps of up to
//              kMergeGap bytes merged), cut into messages of at most kMessageBytes.
//   hot blocks a kBlock-byte block that changed in kHotScans of the last 16 scans is a counter or a timer the game ticks on its own: it is
//              left out from then on (logged once with its offset), so the stream stays quiet.
//   catch-up   the join's snapshot is the save the server's autosave wrote after the ask. baseline(gen) keeps the regions as they were at
//              the ask (pkp_world_snapshot.h calls it there); stream(slot, gen) asks for the slot's catch-up: at the next scan every byte
//              that differs between that baseline and the scan goes to that slot only (kFieldCatchUp). Bytes the snapshot already holds
//              are written again with the same value, so nothing in between is lost.
// Threads: baseline() and game_frame() on the game thread, stream() and take() on the main thread.
#pragma once
#include <cstdint>
#include <vector>

#include "world/proto/pkp_world_proto.h"

namespace nxrt::games::pkp::world::server::regions {

inline constexpr int kScanFrames = 15;
inline constexpr size_t kMergeGap = 16;
inline constexpr size_t kMessageBytes = 256 * 1024;
inline constexpr size_t kBlock = 64;
inline constexpr int kHotScans = 8;
inline constexpr unsigned kBaselines = 4;   // asks kept (a rejoin during a save, a retry)

void start(uint64_t base);
void stop();
void baseline(uint32_t gen);                  // game thread, at the autosave ask
void stream(unsigned slot, uint32_t gen);     // main thread: the slot's stream started from the save of ask `gen`
void game_frame(bool stage_up);

struct Out {
    int slot = -1;   // -1: every streaming player; else that slot's catch-up
    proto::FieldDelta delta;
};
std::vector<Out> take();

// H13: game-thread shadow copy digest and full snapshot (excluding hot blocks) for drift detection.
bool shadow_digest(uint64_t* hash, std::vector<uint8_t>* hot_mask, uint32_t* seq);
bool shadow_snapshot(std::vector<uint8_t>* flat, std::vector<uint8_t>* hot_mask);

}  // namespace nxrt::games::pkp::world::server::regions
