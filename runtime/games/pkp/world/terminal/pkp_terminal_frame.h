// SPDX-License-Identifier: GPL-3.0-or-later
// Zero-up client frame for recompia-world: replaces the ~60-call in-world frame (0xb8400 / 0xb8180) with 0 calls and adds back
// strictly the verified A1/A2/A6 visual/locomotion minimum + pure puppet sync, plus outside-frame cut-roots (0x3128a0, 0xbb244,
// 0x2de8d4, 0x3fb9e0, 0x298b20, 0x2d9b20).
#pragma once
#include <cstdint>

#include "core/pkp_hook_set.h"

namespace nxrt::games::pkp::world::terminal::frame {

void install(HookSet& hooks, uint64_t base);
void remove();
// True once the stage loader (0x241e60) has finished bring-up: world_up, GM+kStateSaveReady != 0, and kPadGateBit clear.
bool stage_ready(uint64_t base);

}  // namespace nxrt::games::pkp::world::terminal::frame
