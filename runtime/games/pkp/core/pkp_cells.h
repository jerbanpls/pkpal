// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKP2NX contributors
// What stands in the world's cells, and the cells along a line. A cell is int((v + 102400) / 100) for x and z, y / 100 for y; the world
// has 2048 x 128 x 2048 of them. Game threads: reads only, no maths library.
#pragma once
#include <cstdint>

#include "core/pkp_guest.h"
#include "core/pkp_layout.h"

namespace nxrt::games::pkp::cells {

inline bool inside(int x, int y, int z) { return x >= 0 && x <= 2047 && z >= 0 && z <= 2047 && y >= 0 && y <= 127; }

// The block at a cell, 0 for none.
inline uint16_t block_at(uint64_t base, int x, int y, int z) {
    const uint64_t world = inside(x, y, z) ? guest::rd<uint64_t>(base + layout::kWorld) : 0;
    if (!world) return 0;
    const uint64_t map = guest::rd<uint64_t>(world + layout::kWorldChunkMap), cells = guest::rd<uint64_t>(world + layout::kWorldCells);
    if (!map || !cells) return 0;
    const uint16_t chunk = guest::rd<uint16_t>(map + static_cast<uint64_t>((x >> 5) + (z >> 5) * 64) * 2);
    if (chunk >= layout::kChunkSlots) return 0;
    return guest::rd<uint16_t>(cells + chunk * layout::kChunkBytes + static_cast<uint64_t>((x & 31) | ((z & 31) << 5) | (y << 10)) * 3) & 0x7ff;
}

// Calls at(x, y, z) for each cell the line from `from` along `dir` enters, not for the one it starts in, until at() says true or 128 cells.
template <class At>
void walk(const float from[3], const float dir[3], At&& at) {
    constexpr float kEdge[3] = {102400.f, 0.f, 102400.f};
    int cell[3], step[3];
    float each[3], next[3];
    for (int i = 0; i < 3; ++i) {
        const float d = __builtin_fabsf(dir[i]);
        cell[i] = static_cast<int>(__builtin_floorf((from[i] + kEdge[i]) / 100.f));
        step[i] = dir[i] > 0.f ? 1 : -1;
        each[i] = d > 1e-6f ? 100.f / d : 1e30f;
        const float edge = static_cast<float>(cell[i] + (dir[i] > 0.f)) * 100.f - kEdge[i];
        next[i] = d > 1e-6f ? __builtin_fabsf(edge - from[i]) / d : 1e30f;
    }
    for (int n = 0; n < 128; ++n) {
        const int i = next[0] <= next[1] && next[0] <= next[2] ? 0 : next[1] <= next[2] ? 1 : 2;
        cell[i] += step[i];
        next[i] += each[i];
        if (at(cell[0], cell[1], cell[2])) return;
    }
}

}  // namespace nxrt::games::pkp::cells
