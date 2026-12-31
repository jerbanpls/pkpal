// SPDX-License-Identifier: GPL-3.0-or-later
// Unlimited crafting storage range (pkp_craft_range.cpp): crafting stations use every placed storage box, chest and crate, at any
// distance. Setting: Key::CraftRange ([pkp] "craft_range"), read live. By cycalo (Pokopia Editor), as a Modtopia mod.
#pragma once
#include "core/pkp_feature.h"

namespace nxrt::games::pkp {

extern const Feature kCraftRangeFeature;

}  // namespace nxrt::games::pkp
