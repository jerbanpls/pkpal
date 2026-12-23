// SPDX-License-Identifier: GPL-3.0-or-later
// World server mode: ground items (pkp_world_drops.h).
#include "world/shared/pkp_world_drops.h"

#include <cstring>

#include "core/pkp_guest.h"
#include "core/pkp_items.h"
#include "core/pkp_layout.h"

namespace nxrt::games::pkp::world::drops {
namespace {

uint64_t slot_entry(uint64_t mgr, uint16_t net) {
    if (net < layout::kDropImportantCount) return mgr + layout::kDropImportant + net * layout::kDropEntrySize;
    const uint32_t i = net - layout::kDropImportantCount;
    return i < layout::kDropNormalCount ? mgr + layout::kDropNormal + i * layout::kDropEntrySize : 0;
}

bool read_entry(uint64_t entry, Ground* g) {
    if (!guest::ok(entry, layout::kDropEntrySize)) return false;
    const uint64_t el = guest::rd<uint64_t>(entry);
    if (!guest::ok(el, layout::kDropElemPos + 0x10)) return false;
    const uint32_t w = guest::rd<uint32_t>(el + layout::kDropElemItem);
    const uint8_t n = guest::rd<uint8_t>(el + layout::kDropElemCount);
    if (!(w & items::kIdMask) || !n) return false;
    g->entry = entry;
    g->item = w & 0x7fffffff;
    g->count = n;
    for (int k = 0; k < 3; ++k) g->pos[k] = guest::rd<float>(el + layout::kDropElemPos + 4 * k);
    return true;
}

}  // namespace

uint64_t manager(uint64_t base) {
    const uint64_t gm = base ? guest::deref(base + layout::kGameState) : 0;
    const uint64_t m = guest::ok(gm, layout::kDropManager + 8) ? guest::rd<uint64_t>(gm + layout::kDropManager) : 0;
    return guest::ok(m, layout::kDropNormal + layout::kDropNormalCount * layout::kDropEntrySize) ? m : 0;
}

std::vector<Ground> list(uint64_t base) {
    std::vector<Ground> v;
    const uint64_t m = manager(base);
    if (!m) return v;
    for (uint32_t n = 0; n < layout::kDropImportantCount + layout::kDropNormalCount; ++n) {
        Ground g;
        if (!read_entry(slot_entry(m, static_cast<uint16_t>(n)), &g)) continue;
        g.net = static_cast<uint16_t>(n);
        v.push_back(g);
    }
    return v;
}

uint64_t entry_of(uint64_t base, uint16_t net) {
    const uint64_t m = manager(base);
    Ground g;
    return m && read_entry(slot_entry(m, net), &g) ? g.entry : 0;
}

int net_of(uint64_t base, uint64_t entry) {
    const uint64_t m = manager(base);
    if (!m || entry < m) return -1;
    const uint64_t imp = m + layout::kDropImportant, nor = m + layout::kDropNormal;
    if (entry >= imp && entry < imp + layout::kDropImportantCount * layout::kDropEntrySize && (entry - imp) % layout::kDropEntrySize == 0)
        return static_cast<int>((entry - imp) / layout::kDropEntrySize);
    if (entry >= nor && entry < nor + layout::kDropNormalCount * layout::kDropEntrySize && (entry - nor) % layout::kDropEntrySize == 0)
        return static_cast<int>(layout::kDropImportantCount + (entry - nor) / layout::kDropEntrySize);
    return -1;
}

uint64_t spawn(::Ctx* c, uint64_t base, uint32_t item, uint8_t count, const float pos[3]) {
    const uint64_t m = manager(base);
    if (!m) return 0;
    const uint64_t sp = guest::scratch(c, 0x200);
    // 0x74f7a0: x2 = the position (16 bytes read), x3 = the fling vector (12 bytes read; zero: the item lies where it is put)
    const uint64_t slot = sp + 0x40, at = sp + 0x60, fling = sp + 0x70;
    std::memset(reinterpret_cast<void*>(sp), 0, 0x80);   // the stack argument [sp], the slot, the position and the fling
    guest::wr<uint64_t>(slot, base + layout::kItemSlotVtable);
    guest::wr<uint32_t>(slot + items::kSlotPayload, item & 0x7fffffff);
    guest::wr<uint8_t>(slot + items::kSlotPayload + 4, count);
    for (int k = 0; k < 3; ++k) guest::wr<float>(at + 4 * k, pos[k]);
    guest::wr<float>(at + 12, 1.0f);
    return guest::call_n<8>(c, base + layout::kDropSpawn, {m, slot, at, fling, 0, 0, 0, 0}, sp);
}

void remove(::Ctx* c, uint64_t base, uint64_t entry) {
    if (entry) guest::call(c, base + layout::kDropRemove, entry, 1);
}

}  // namespace nxrt::games::pkp::world::drops
