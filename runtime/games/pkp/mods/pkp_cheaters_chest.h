// SPDX-License-Identifier: GPL-3.0-or-later
// Cheaters Chest (pkp_cheaters_chest.cpp).
#pragma once
#include "core/pkp_feature.h"

namespace nxrt::games::pkp {
extern const Feature kCheatersChestFeature;
// The chest's slots of the shared store.
inline constexpr uint16_t kChestFirst = 1170, kChestSlots = 120;
}
