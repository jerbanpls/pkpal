// SPDX-License-Identifier: GPL-3.0-or-later
// Game layer: the length of a contents action (a record's action list: [id, args...] one after another, the interpreter 0x12f690
// steps each by its case's own size). RE: modding-docs coop-v2/ESCORT-WALK-RE.md section 7.
//
// The lengths: the cases of 0x12f690 (each case's `str w8, [x20], #size`, its jump tables read from the image), and for the ids whose
// case computes it otherwise the length every content file agrees on (#7090..#8399: 2581 of 2628 action lists end exactly at their
// next header with these lengths). Ids left out: no fixed length (0x901, 0xe01, 0xef4 differ between records) or too few uses to
// tell (0x10, 0x870). A walk stops at an id this does not know: what follows it is not read.
#pragma once
#include <cstdint>

#include "core/pkp_contents_lists.h"
#include "core/pkp_guest.h"
#include "core/pkp_layout.h"

namespace nxrt::games::pkp::contentsactions {

constexpr uint32_t kFileRecordMax = 1024;   // a content file's headers walked at most
constexpr uint32_t kListMax = 64;           // actions of one record walked at most

// An action's length in words, its id included; 0: not known (the walk stops there).
constexpr uint32_t words(uint32_t id) {
    switch (id) {
    case 0xa: case 0xb: case 0xc: case 0xf: case 0x4e2: case 0x514: case 0x517: case 0x561: case 0x7d0: case 0x839: case 0x933:
    case 0xbc2: case 0xbc7: case 0xbd6: case 0xdb1: case 0xded: case 0xe4c: case 0xe6a: case 0xe74: case 0xf46: case 0x122a:
        return 2;
    case 0x1: case 0x14: case 0x15: case 0x7d1: case 0x7da: case 0x834: case 0x836: case 0x852: case 0x866: case 0x8fc: case 0x8fe:
    case 0x92e: case 0x960: case 0xbb8: case 0xbbd: case 0xbc0: case 0xbea: case 0xc1c: case 0xc85: case 0xd69: case 0xdac:
    case 0xdc6: case 0xdd4: case 0xe56: case 0xe57: case 0xe60: case 0xe6d: case 0xe70: case 0xe72: case 0xedd: case 0xede:
    case 0xef3: case 0xf0a: case 0x119e: case 0x11a8: case 0x11f8: case 0x1234:
        return 3;
    case 0x4ab: case 0x835: case 0x8ca: case 0x902: case 0xbc1: case 0xbcc: case 0xc27: case 0xdc4: case 0xdf2: case 0xdf4:
    case 0xdf6: case 0xe0b: case 0xe11: case 0xef5: case 0x1194: case 0x125c:
        return 4;
    case 0x4a6: case 0x4b1: case 0x4b2: case 0x7df: case 0x83e: case 0xc1e: case 0xde8: case 0xe42: case 0xe51: case 0x122f:
        return 5;
    case 0x3f2: case 0x4b0: case 0x9ce: case 0xdc0: case 0xdc3:
        return 6;
    case 0x3e8: case 0x9c4: case 0xdb4: case 0xdb7: case 0xdc1: case 0xdcd: case 0xdd0:
        return 7;
    case 0xdb6: case 0xdca: case 0xe02:
        return 8;
    case 0xd68: case 0xe10: case 0x128e: case 0x1298:
        return 9;
    default:
        return 0;
    }
}

// A pool record's action list (layout::kContentsPool*): its first action (record + kContentsRecActions, inside its content's file)
// and its action count (the file header whose id and action offset agree with the record, [10]). False when the content's file is
// not loaded or no header agrees: the layout is not as read, and nothing is walked.
inline bool list_of(uint64_t sc, uint64_t rec, uint64_t* first, uint32_t* count) {
    if (!sc || !guest::ok(rec + layout::kContentsRecActions, 8)) return false;
    const uint16_t content = contentslists::content_id(sc, guest::rd<uint32_t>(rec + layout::kContentsRecEntry));
    if (!content || content >= layout::kContentsFileMax) return false;
    const uint64_t slot = sc + layout::kContentsFiles + content * 8ull;
    const uint64_t desc = guest::ok(slot, 8) ? guest::rd<uint64_t>(slot) : 0;
    if (!desc || !guest::ok(desc + layout::kContentsFilePtr, 8) || !guest::rd<uint8_t>(desc + layout::kContentsFileLoaded)) return false;
    const uint64_t file = guest::rd<uint64_t>(desc + layout::kContentsFilePtr);
    if (!file || !guest::ok(file, 4)) return false;
    const uint32_t n = guest::rd<uint32_t>(file);
    const uint32_t id = guest::rd<uint32_t>(rec + layout::kContentsRecId);
    const uint64_t actions = guest::rd<uint64_t>(rec + layout::kContentsRecActions);
    if (n == 0 || n > kFileRecordMax || !guest::ok(file + 4, 4ull * n)) return false;
    for (uint32_t i = 0; i < n; ++i) {
        const uint64_t hdr = file + guest::rd<uint32_t>(file + 4 + 4ull * i);
        if (!guest::ok(hdr, 11 * 4)) continue;
        if (guest::rd<uint32_t>(hdr) != id || file + guest::rd<uint32_t>(hdr + 9 * 4) != actions) continue;
        *first = actions;
        *count = guest::rd<uint32_t>(hdr + 10 * 4);
        return true;
    }
    return false;
}

// How a walk ended: every action seen, fn asked to stop, an id with no known length (at *stop_id), or words not readable.
enum class Walk : uint8_t { Ended, Stopped, Unknown, Unreadable };

// Calls fn(at, id, words) for each action of the record's list in order (at most kListMax) until fn returns true.
template <class Fn>
Walk each_action(uint64_t sc, uint64_t rec, Fn&& fn, uint32_t* stop_id = nullptr) {
    uint64_t at = 0;
    uint32_t count = 0;
    if (!list_of(sc, rec, &at, &count)) return Walk::Unreadable;
    for (uint32_t i = 0; i < count && i < kListMax; ++i) {
        if (!guest::ok(at, 4)) return Walk::Unreadable;
        const uint32_t id = guest::rd<uint32_t>(at);
        const uint32_t n = words(id);
        if (!n) {
            if (stop_id) *stop_id = id;
            return Walk::Unknown;
        }
        if (!guest::ok(at, 4ull * n)) return Walk::Unreadable;
        if (fn(at, id, n)) return Walk::Stopped;
        at += 4ull * n;
    }
    return Walk::Ended;
}

}  // namespace nxrt::games::pkp::contentsactions
