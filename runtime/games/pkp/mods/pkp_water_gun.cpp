// SPDX-License-Identifier: GPL-3.0-or-later AND MIT
// Water Gun Area. From the mod "Simple Cheats" by Doker (https://github.com/tenn6871/poch, commit 158e4aeed51228f966bd97912af8c0a2cbbdfad5),
// a Modtopia code mod for game 2.0.1; the addresses below are game 3.0.0's.
//
// MIT License
//
// Copyright (c) 2026 Doker
//
// Permission is hereby granted, free of charge, to any person obtaining a copy
// of this software and associated documentation files (the "Software"), to deal
// in the Software without restriction, including without limitation the rights
// to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
// copies of the Software, and to permit persons to whom the Software is
// furnished to do so, subject to the following conditions:
//
// The above copyright notice and this permission notice shall be included in all
// copies or substantial portions of the Software.
//
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
// IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
// FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
// AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
// LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
// OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
// SOFTWARE.
//
// The original hooked main+0x5a1494 (3.0.0 +0x608a94), a tbz: the loop head of the shot's cell list (x22 = index, x24 = target cell,
// x25 = the cell triple the iteration uses). Every pass to the next iteration goes through the latch 0x608a80..0x608a8c and the first one
// through the b at 0x6089a0, so the same work is done there: the cell for index 0 at the b, the next index's cell at the latch's cmp.
#include "mods/pkp_water_gun.h"

#include <cstdint>
#include <cstring>

#include "core/pkp_guest.h"
#include "core/pkp_layout.h"
#include "core/pkp_settings.h"
#include "nxrt/log.h"

namespace nxrt::games::pkp {
namespace {

constexpr uint64_t kWaterCount = M(0x608984);   // mid: ldrb w8, [sp, #0x182]: the shot's cell count
constexpr uint64_t kWaterFirst = M(0x6089a0);   // mid: the b into the loop, index 0 (x22 = 0, x24 = target cell, x25 = sp + 0x4a)
constexpr uint64_t kWaterNext = M(0x608a8c);    // mid: the loop latch's cmp x22, x8 (x22 = the next index, x8 = the count)
constexpr uint64_t kGameMgrPermissions = 0xac, kGameMgrOnline = 0xb0;   // of layout::kGameState

uint64_t g_base = 0;
int8_t g_offsets[100][2];

// The Water Gun's cells, nearest ring first (the original's order): offsets -4..5 in x and z, sorted by ring (Chebyshev) then distance.
void build_offsets() {
    unsigned n = 0;
    for (int z = -4; z <= 5; ++z)
        for (int x = -4; x <= 5; ++x) {
            g_offsets[n][0] = static_cast<int8_t>(x);
            g_offsets[n++][1] = static_cast<int8_t>(z);
        }
    for (unsigned i = 1; i < 100; ++i) {
        const int8_t x = g_offsets[i][0], z = g_offsets[i][1];
        const int rx = x < 0 ? -x : x, rz = z < 0 ? -z : z;
        const int ring = rx > rz ? rx : rz, distance = x * x + z * z;
        unsigned j = i;
        while (j > 0) {
            const int px = g_offsets[j - 1][0], pz = g_offsets[j - 1][1];
            const int prx = px < 0 ? -px : px, prz = pz < 0 ? -pz : pz;
            const int pring = prx > prz ? prx : prz;
            if (pring < ring || (pring == ring && px * px + pz * pz <= distance)) break;
            g_offsets[j][0] = static_cast<int8_t>(px);
            g_offsets[j][1] = static_cast<int8_t>(pz);
            --j;
        }
        g_offsets[j][0] = x;
        g_offsets[j][1] = z;
    }
}

// The area in cells, 0 for the game's own: also while no world is loaded or a Link Play session is open. The flag the game's own IsOnline
// (layout::kIsOnline) reads is read directly, so a hook handler need not call game code.
int area() {
    const int cells = settings::live_int(settings::Key::WaterGunArea);
    if (cells <= 0) return 0;
    const uint64_t mgr = guest::deref(g_base + layout::kGameState);
    uint32_t permissions = 0;
    uint8_t online = 1;
    if (!mgr || !guest::read(mgr + kGameMgrPermissions, permissions) || !guest::read(mgr + kGameMgrOnline, online)) return 0;
    return permissions && !(online & 1) ? (cells < 100 ? cells : 100) : 0;
}

// ---- the Water Gun's area ----
// The cell for shot index x22 goes to sp + 0x4a (x, y, z as int16), around the target cell x24 (x at +0, z at +4) at entry 0's row
// (sp + 0x4c); the iteration is made to read it (x25).
void water_cell(::Ctx* c) {
    const int desired = area();
    if (!desired) return;
    const uint64_t sp = c->x[31], target = c->x[24], index = c->x[22];
    if (!sp || !target || index >= static_cast<uint64_t>(desired)) return;
    int16_t coords[3];
    if (!guest::read(target, coords[0]) || !guest::read(target + 4, coords[2]) || !guest::read(sp + 0x4c, coords[1])) return;
    coords[0] = static_cast<int16_t>(coords[0] + g_offsets[index][0]);
    coords[2] = static_cast<int16_t>(coords[2] + g_offsets[index][1]);
    std::memcpy(reinterpret_cast<void*>(sp + 0x4a), coords, sizeof coords);
    c->x[25] = sp + 0x4a;
}

int hook_water_count(::Ctx* c, uint64_t, void*) {
    const int desired = area();
    if (!desired) return 0;
    const uint64_t sp = c->x[31];
    uint8_t count = 0;
    if (!sp || !guest::read(sp + 0x182, count) || !count) return 0;
    guest::wr<uint8_t>(sp + 0x182, static_cast<uint8_t>(desired));
    return 0;
}
int hook_water_first(::Ctx* c, uint64_t, void*) {
    water_cell(c);
    return 0;
}
int hook_water_next(::Ctx* c, uint64_t, void*) {
    if (c->x[22] < (c->x[8] & 0xff)) water_cell(c);   // only for an iteration that will run
    return 0;
}

void install(const FeatureInstall& in) {
    g_base = in.base;
    build_offsets();
    if (!in.hooks.add_mid(in.base + kWaterCount, &hook_water_count) || !in.hooks.add_mid(in.base + kWaterFirst, &hook_water_first) ||
        !in.hooks.add_mid(in.base + kWaterNext, &hook_water_next))
        NXLOG_W("water_gun", "a hook was refused: the area stays the game's own");
}

}  // namespace

const Feature kWaterGunFeature = {.name = "water_gun_area", .install = &install};

}  // namespace nxrt::games::pkp
