// SPDX-License-Identifier: GPL-3.0-or-later
// Settings > Mods > "Finish crafting now": every item-making job in progress is sped up so the game's own tick finishes it.
#pragma once
#include <cstdint>

#include "core/pkp_feature.h"

namespace nxrt::games::pkp::finish_craft {

// Game thread (the Settings screen's store hook). True when at least one job was sped up. Refuses (false) on a Link Play visitor,
// at the title and on game 2.0.1a.
bool finish_all(::Ctx* c);

extern const Feature kFinishCraftFeature;

}  // namespace nxrt::games::pkp::finish_craft
