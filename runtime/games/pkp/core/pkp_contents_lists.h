// SPDX-License-Identifier: GPL-3.0-or-later
// Game layer: the contents scheduler's trigger lists and records (modding-docs coop-v2/sync-overhaul/RE-Q5-Q11-Q14-scheduler.md
// 14.1), read as the game walks them. One walk for every co-op file that looks for a record in a list (the building-done repair, the
// intents' "a record waits" test), and one scan of a record's condition words (the intents' test, the actor ledger's credit of a request
// outcome's follow-up record).
//
// SC = *(*(main + layout::kGameState) + layout::kContentsScheduler). A list at SC + layout::kContentsLists + i * kContentsListSize:
// +0x10 its first node, u32 +0x24 its record count; a node: +0 the record, +0x10 the next node (the list's own address ends it).
// The walk stops at the count, at kWalkMax nodes, at a null node or at the list itself.
#pragma once
#include <algorithm>
#include <cstdint>

#include "core/pkp_guest.h"
#include "core/pkp_layout.h"

namespace nxrt::games::pkp::contentslists {

constexpr uint32_t kWalkMax = 4096;   // nodes walked in one trigger list
constexpr uint64_t kCondMax = 4096;   // bytes of one condition scanned

// The scheduler SC, or 0 while the game state or it is not there.
inline uint64_t scheduler(uint64_t base) {
    const uint64_t gm = guest::rd<uint64_t>(base + layout::kGameState);
    return gm && guest::ok(gm + layout::kContentsScheduler, 8) ? guest::rd<uint64_t>(gm + layout::kContentsScheduler) : 0;
}

// How a walk ended: every node seen, fn asked to stop at a record, or a list or node that could not be read.
enum class Walk : uint8_t { Ended, Stopped, Broken };

// Calls fn(record) for each record of the list at SC + list, in list order, until fn returns true.
template <class Fn>
Walk each_record(uint64_t sc, uint64_t list, Fn&& fn) {
    const uint64_t l = sc + list;
    if (!guest::ok(l, layout::kContentsListCount + 4)) return Walk::Broken;
    const uint32_t n = guest::rd<uint32_t>(l + layout::kContentsListCount);
    uint64_t node = guest::rd<uint64_t>(l + layout::kContentsListFirst);
    for (uint32_t i = 0; i < n && i < kWalkMax && node && node != l; ++i) {
        if (!guest::ok(node, layout::kContentsNodeNext + 8)) return Walk::Broken;
        const uint64_t rec = guest::rd<uint64_t>(node);
        node = guest::rd<uint64_t>(node + layout::kContentsNodeNext);
        if (fn(rec)) return Walk::Stopped;
    }
    return Walk::Ended;
}

// The content id of the record's content entry index (record + layout::kContentsRecEntry), or 0 when it is not readable.
inline uint16_t content_id(uint64_t sc, uint32_t index) {
    if (!sc || index >= layout::kContentsEntryCount) return 0;
    const uint64_t entry = sc + layout::kContentsEntries + index * layout::kContentsEntrySize;
    return guest::ok(entry + layout::kContentsEntryId, 2) ? guest::rd<uint16_t>(entry + layout::kContentsEntryId) : 0;
}

// How a condition scan ended: fn took a leaf, none did, or the words could not be read.
enum class Scan : uint8_t { Found, None, Unreadable };

// A record's condition words at cond ([kind, negate, args...]; an AND / OR node has u32 +0xc its body's size in words, children
// from +0x10): calls fn(leaf, left) for each word equal to kind whose next word (negate) is 0, with left the bytes from that word to
// the condition's end, until fn returns true. A condition that is one leaf is read leaf_max bytes long. The scan is by words, not by
// the tree, so an argument word equal to kind can match too: a caller accepts that over-match or tests the leaf's arguments.
template <class Fn>
Scan each_leaf(uint64_t cond, uint32_t kind, uint64_t leaf_max, Fn&& fn) {
    if (!guest::ok(cond, 16)) return Scan::Unreadable;
    const uint32_t top = guest::rd<uint32_t>(cond);
    uint64_t size = leaf_max;
    if (top == layout::kContentsCondAnd || top == layout::kContentsCondOr) size = 16 + 4ull * guest::rd<uint32_t>(cond + 12);
    size = std::min(size, kCondMax);
    if (!guest::ok(cond, size)) return Scan::Unreadable;
    for (uint64_t at = 0; at + 12 <= size; at += 4)
        if (guest::rd<uint32_t>(cond + at) == kind && guest::rd<uint32_t>(cond + at + 4) == 0 && fn(cond + at, size - at))
            return Scan::Found;
    return Scan::None;
}

}  // namespace nxrt::games::pkp::contentslists
