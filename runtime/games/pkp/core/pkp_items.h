// SPDX-License-Identifier: GPL-3.0-or-later
// Game layer: an item slot's fields and an item's name, for every hook file that reads items (the inventory sort, the crafting
// search, the item editor). The addresses are in pkp_layout.h.
//
// A slot is 16 bytes: a vtable qword (main + layout::kItemSlotVtable), a packed u32 (bits 0..12 the item id, 0 = empty; 13..20, 21..25,
// 26..30 per-item data; bit 31 is the bitfield's padding) and a u8 count at +0xc. Only the 8 bytes from +8 (the payload) ever move, and
// of those the game's whole-bag copies move the word's bits 0..30 and the count only (kMoved); every slot keeps its vtable
// (measured with page traps and snapshot diffs in scripted runs, main 2.0.1a; the game's own sort 0x71005b25e0 moves the same fields).
// Inventory kind 0 is the player's bag: 120 slots, then kind 4 (10 slots at bag + 0x780, a separate sub-area). The other kinds are
// containers: count slots from slot `first` of a store (0x71002ee4bc (type, id, &first, &count)); 0x7100e6dc2c (player, kind, type, id,
// use_temp) returns the bag or the store. While an item is held the bag screen works on a temp copy (layout::kItemTempFlag) and copies
// it back on placement / close. Two stacks merge when their packed words are equal and the count stays within the max stack
// (layout::kMaxStack, one value for every item).
#pragma once
#include <algorithm>
#include <cstdint>
#include <string>

#include "core/pkp_guest.h"
#include "core/pkp_layout.h"
#include "core/pkp_tables.h"

namespace nxrt::games::pkp::items {

constexpr uint64_t kSlotSize = 16, kSlotPayload = 8;
constexpr uint32_t kIdMask = 0x1fff;
constexpr uint64_t kCountMask = uint64_t{0xff} << 32;

// The payload's fields.
constexpr uint32_t id_of(uint64_t p) { return static_cast<uint32_t>(p) & kIdMask; }
constexpr uint32_t count_of(uint64_t p) { return static_cast<uint32_t>((p >> 32) & 0xff); }
constexpr uint64_t with_count(uint64_t p, uint32_t n) { return (p & ~kCountMask) | (uint64_t{n} << 32); }
// What a copy of a slot moves (the word's bits 0..30 and the count), and src's moved into dst (dst keeps its bit 31 and padding).
constexpr uint64_t kMoved = uint64_t{0x7fffffff} | kCountMask;
constexpr uint64_t moved_of(uint64_t p) { return p & kMoved; }
constexpr uint64_t moved_into(uint64_t dst, uint64_t src) { return (dst & ~kMoved) | (src & kMoved); }

// The bag's slots the player has open now (the save's upgrades), never more than the bag holds.
inline uint32_t bag_open_slots(::Ctx* c, uint64_t base) {
    return std::min<uint32_t>(guest::call(c, base + layout::kBagCapacity, 0) & 0xff, layout::kBagSlots);
}

// An item's record in the item table (the table at +0 while the manager does not hold it yet, pkp_tables.h); 0 if none.
inline uint64_t record(::Ctx* c, uint64_t base, uint32_t id) {
    const uint64_t row = tables::row_or_first(c, base, layout::kItemTable, id);
    return row && guest::ok(row + 8, 8) ? guest::rd<uint64_t>(row + 8) : 0;
}

// An item's singular name in the game's language (UTF-8, lower case, may hold markup tags); empty when the item has none.
inline std::string name(::Ctx* c, uint64_t base, uint32_t id) {
    std::string out;
    const uint64_t rec = id ? record(c, base, id) : 0;
    const uint16_t nid = rec && guest::ok(rec + layout::kItemNameId, 2) ? guest::rd<uint16_t>(rec + layout::kItemNameId) : 0;
    if (!nid || nid > layout::kNameIdMax) return out;
    const uint64_t p = guest::call(c, base + layout::kNameOf, nid, 0);
    for (uint64_t a = p; p && out.size() < 200 && guest::ok(a, 1); ++a) {
        const char ch = guest::rd<char>(a);
        if (!ch) break;
        out += ch;
    }
    return out;
}

// The item's name without the markup tags (<...>), cut to out's room; empty when it has none.
inline void plain_name(::Ctx* c, uint64_t base, uint32_t id, char* out, size_t len) {
    size_t n = 0;
    bool tag = false;
    for (const char ch : name(c, base, id)) {
        if (ch == '<') tag = true;
        else if (ch == '>') tag = false;
        else if (!tag && n + 1 < len) out[n++] = ch;
    }
    if (len) out[n] = 0;
}

}  // namespace nxrt::games::pkp::items
