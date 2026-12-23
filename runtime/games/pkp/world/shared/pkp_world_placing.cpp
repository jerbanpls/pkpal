// SPDX-License-Identifier: GPL-3.0-or-later
// World server mode: what a bag item places and the placed parts (pkp_world_placing.h).
#include "world/shared/pkp_world_placing.h"

#include "core/pkp_guest.h"
#include "core/pkp_items.h"
#include "core/pkp_layout.h"
#include "world/shared/pkp_world_cells.h"

namespace nxrt::games::pkp::world::placing {
namespace {

namespace L = layout;

uint64_t got(uint64_t base, uint64_t entry) { return guest::deref(base + entry); }   // the global the GOT entry points at

}  // namespace

ItemPlaces item_places(::Ctx* c, uint64_t base, uint32_t item_id) {
    ItemPlaces p;
    const uint64_t rec = items::record(c, base, item_id & items::kIdMask);
    if (!rec || !guest::ok(rec + L::kItemKindByte, 1)) return p;
    p.kind = guest::rd<uint8_t>(rec + L::kItemKindByte);
    if (p.kind == L::kItemKindBlock) p.block = guest::rd<uint16_t>(rec + L::kItemBlockId);
    return p;
}

uint64_t part_at(uint64_t base, int x, int y, int z, bool anchored_here) {
    const uint64_t w = cells::world(base);
    if (!w || x < 0 || x > cells::kMaxXZ || z < 0 || z > cells::kMaxXZ || y < 0 || y > cells::kMaxY) return 0;
    const uint64_t map = guest::rd<uint64_t>(w + L::kWorldChunkMap);
    if (!guest::ok(map, 0x2000)) return 0;
    const uint64_t chunk = guest::rd<uint16_t>(map + static_cast<uint64_t>((x >> 5) + (z >> 5) * 64) * 2);
    if (chunk >= L::kChunkSlots) return 0;
    const uint64_t local = static_cast<uint64_t>((y << 10) | ((z & 31) << 5) | (x & 31));
    const uint64_t handles = guest::rd<uint64_t>(got(base, L::kPartHandlesGot));
    const uint64_t layer = guest::rd<uint64_t>(w + chunk * L::kPartLayerStride + L::kPartLayer);
    if (!handles || !layer || !guest::ok(handles + (local + chunk * 0x20000) * 2, 2) || !guest::ok(layer + local * 3 + 2, 1)) return 0;
    const uint32_t h = guest::rd<uint16_t>(handles + (local + chunk * 0x20000) * 2) |
                       (static_cast<uint32_t>(guest::rd<uint8_t>(layer + local * 3 + 2) & 0xf) << 16);
    const uint64_t pool = guest::rd<uint64_t>(w + L::kPartPool);
    if (!pool || h - 1 >= 0xc7fff || h >= guest::rd<uint32_t>(pool + L::kPartPoolCap)) return 0;
    const uint64_t recs = guest::rd<uint64_t>(got(base, L::kPartRecordsGot));
    const uint64_t rec = recs + static_cast<uint64_t>(guest::rd<uint32_t>(pool + h * 4ull + L::kPartPoolIndex)) * 0x10;
    if (!recs || !guest::ok(rec, 0x10)) return 0;
    if (anchored_here) {
        const uint32_t v = guest::rd<uint32_t>(rec + 4);
        if (((v >> 13) & 0x1f) != static_cast<uint32_t>(x & 31) || ((v >> 25) & 0x1f) != static_cast<uint32_t>(z & 31) ||
            ((v >> 18) & 0x7f) != static_cast<uint32_t>(y))
            return 0;
    }
    return rec;
}

uint16_t part_id(uint64_t rec) { return rec ? static_cast<uint16_t>(guest::rd<uint32_t>(rec + 4) & 0xfff) : 0; }

bool part_anchor(::Ctx* c, uint64_t base, uint64_t rec, int16_t out[3]) {
    if (!rec) return false;
    const uint64_t sp = guest::scratch(c, 0x100);
    const uint64_t pos = sp + 0x40;
    guest::wr<uint64_t>(pos, 0);
    guest::call(c, base + L::kPartAnchor, rec, pos, 0, 0, 0, sp);
    for (int k = 0; k < 3; ++k) out[k] = static_cast<int16_t>(guest::rd<uint16_t>(pos + 2 * k));
    return true;
}

uint32_t part_item(::Ctx* c, uint64_t base, uint16_t part) {
    if (!part) return 0;
    return static_cast<uint32_t>(guest::call(c, base + L::kPartItem, part, 0, 0, 0, 0, guest::scratch(c, 0x100))) & 0xffff;
}

}  // namespace nxrt::games::pkp::world::placing
