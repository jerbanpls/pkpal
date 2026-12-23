// SPDX-License-Identifier: GPL-3.0-or-later
// World server mode: a container's slots (pkp_world_container.h).
#include "world/shared/pkp_world_container.h"

#include <algorithm>
#include <cstring>

#include "core/pkp_guest.h"
#include "core/pkp_layout.h"

namespace nxrt::games::pkp::world::container {
namespace {

constexpr uint64_t kSlot = 16, kSlotItem = 8, kSlotCount = 0xc;
constexpr uint64_t kScratchRoom = 0x400;   // the two lookups' out words, their stack below

}  // namespace

bool slice(::Ctx* c, uint64_t base, uint32_t kind, uint32_t type, uint32_t id, Slice* out) {
    *out = Slice{};
    const uint64_t sp = guest::scratch(c, kScratchRoom);
    out->store = guest::call(c, base + layout::kStoreOf, 0, kind, type, id, 0, sp);
    const uint64_t words = sp + 0x100;   // u32 first, u32 count
    guest::wr<uint64_t>(words, 0);
    guest::call(c, base + layout::kSliceOf, type, id & 0xffff, words, words + 4, 0, sp);
    out->first = guest::rd<uint32_t>(words);
    out->count = guest::rd<uint32_t>(words + 4);
    return out->store && out->count && out->count <= kMaxSlots && guest::ok(out->store + uint64_t{out->first + out->count} * kSlot, 1);
}

std::vector<proto::BagSlot> read(const Slice& s) {
    std::vector<proto::BagSlot> v(s.count);
    for (uint32_t i = 0; i < s.count; ++i) {
        const uint64_t a = s.store + uint64_t{s.first + i} * kSlot;
        v[i].item = guest::rd<uint32_t>(a + kSlotItem);
        v[i].count = guest::rd<uint8_t>(a + kSlotCount);
    }
    return v;
}

void write(const Slice& s, const std::vector<proto::BagSlot>& slots) {
    const uint32_t n = static_cast<uint32_t>(std::min<size_t>(slots.size(), s.count));
    for (uint32_t i = 0; i < n; ++i) {
        const uint64_t a = s.store + uint64_t{s.first + i} * kSlot;
        guest::wr<uint32_t>(a + kSlotItem, slots[i].item);
        guest::wr<uint8_t>(a + kSlotCount, slots[i].count);
    }
}

uint64_t first_byte(const Slice& s) { return s.store + uint64_t{s.first} * kSlot; }
size_t span(const Slice& s) { return size_t{s.count} * kSlot; }

std::vector<proto::BagSlot> parse(const uint8_t* bytes, uint32_t count) {
    std::vector<proto::BagSlot> v(count);
    for (uint32_t i = 0; i < count; ++i) {
        std::memcpy(&v[i].item, bytes + i * kSlot + kSlotItem, 4);
        v[i].count = bytes[i * kSlot + kSlotCount];
    }
    return v;
}

}  // namespace nxrt::games::pkp::world::container
