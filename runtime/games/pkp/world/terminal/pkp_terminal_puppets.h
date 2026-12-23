// SPDX-License-Identifier: GPL-3.0-or-later
// Clean-room terminal client pure puppet & slot-0 render/animation pipeline.
// Replaces 0x288574 (0x288640/0x2887e0/0x2889c0) and 0x288c80 (vt+0x58/0x26b0f0/vt+0x60/0x288e80) (2.0.1a addresses; on 3.0.0
// 0x2afed0 and 0x2b09a0, whose inlined budget the .cpp ports)
// without running resident AI (vt+0x108), OOB/deferred/unstuck warps (0x265844, 0x268490, 0x26d944),
// or puppet writes to R (slot 0 keeps its own pre/post/locomotion steps under the write wall).
#pragma once

#include <cstdint>

struct Ctx;

namespace nxrt::games::pkp::world::terminal::puppets {

void tick(::Ctx* c, uint64_t base, uint64_t gm, float dt);

}  // namespace nxrt::games::pkp::world::terminal::puppets
