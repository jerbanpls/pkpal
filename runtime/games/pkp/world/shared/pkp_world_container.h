// SPDX-License-Identifier: GPL-3.0-or-later
// World server mode: a container's slots as the game keeps them (modding-docs world-server/P6-NOTES.md 18; re/R7-UI.md section 3).
// A container (a storage box, kind/type/id as the bag / container screen holds them at +0x168 / +0x148 / +0x154) is the slice
// layout::kSliceOf(type, id) of the store layout::kStoreOf(player 0, kind, type, id): 16-byte slots, +8 item word, +0xc count. The
// server reads it to check and run a Container intent; a client reads it to see what its open container screen changed. Both call
// the game's two lookups, so this is game thread only.
#pragma once
#include <cstdint>
#include <vector>

#include "world/proto/pkp_world_proto.h"

struct Ctx;

namespace nxrt::games::pkp::world::container {

inline constexpr size_t kMaxSlots = 1024;   // what the callers' scratch areas hold (a container's slice is at most 200, R7)

struct Slice {
    uint64_t store = 0;
    uint32_t first = 0, count = 0;
};

// The container's slice; false (and *out the lookups' answer, for the log) when the game has none or it is out of range.
bool slice(::Ctx* c, uint64_t base, uint32_t kind, uint32_t type, uint32_t id, Slice* out);
std::vector<proto::BagSlot> read(const Slice& s);   // its slots (item word, count)
void write(const Slice& s, const std::vector<proto::BagSlot>& slots);
// The slice's bytes: guest address s.store + s.first * slot size, span(s) long; parse() reads slots from a copy of them (a client
// compares its live slice with the server's copy of the same bytes).
uint64_t first_byte(const Slice& s);
size_t span(const Slice& s);
std::vector<proto::BagSlot> parse(const uint8_t* bytes, uint32_t count);

}  // namespace nxrt::games::pkp::world::container
