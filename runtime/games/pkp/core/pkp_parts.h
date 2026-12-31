// SPDX-License-Identifier: GPL-3.0-or-later
// Placed parts (furniture, boxes): the record of the part at a cell of the town. Fields: core/pkp_layout.h, kPartPool.
#pragma once
#include <cstdint>

#include "core/pkp_guest.h"
#include "core/pkp_layout.h"

namespace nxrt::games::pkp::parts {

// The 16-byte record of the part placed at a cell, 0 when there is none. The game thread.
inline uint64_t record_at(::Ctx* c, uint64_t base, uint32_t x, uint32_t y, uint32_t z) {
    if (y > 0x7f || (x | z) > 0x7ff) return 0;
    const uint64_t world = guest::deref(base + layout::kWorld), records = guest::deref(guest::deref(base + layout::kPartRecordsGot));
    const uint64_t pool = world ? guest::deref(world + layout::kPartPool) : 0, map = world ? guest::deref(world + layout::kWorldChunkMap) : 0;
    if (!pool || !map || !records) return 0;
    const uint32_t cx = x >> 5, cz = z >> 5;
    const auto chunk = guest::rd<uint16_t>(map + (cx + (cz << 6)) * 2);
    const auto handle = static_cast<uint32_t>(guest::call_n<7>(c, base + layout::kPartHandleAt, {pool, chunk, cx, y, cz, x & 31, z & 31}));
    if (handle - 1 >= 0xc7fff || handle >= guest::rd<uint32_t>(pool + layout::kPartPoolCap)) return 0;
    const uint64_t part = records + uint64_t{guest::rd<uint32_t>(pool + layout::kPartPoolIndex + handle * 4)} * 16;
    return guest::ok(part, 16) ? part : 0;
}

}  // namespace nxrt::games::pkp::parts
