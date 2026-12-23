// SPDX-License-Identifier: GPL-3.0-or-later
// Game layer: the local player walks and runs faster on the ground ([pkp] walk_speed, percent, live; 100 is the game's own speed).
// Game 3.0.0, single-player only.
#pragma once
#include "core/pkp_feature.h"

namespace nxrt::games::pkp {
extern const Feature kWalkSpeedFeature;
}  // namespace nxrt::games::pkp
