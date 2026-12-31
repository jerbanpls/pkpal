// SPDX-License-Identifier: GPL-3.0-or-later
// Resident Battle (pkp_battle.cpp).
#pragma once
#include "core/pkp_feature.h"

namespace nxrt::games::pkp::battle {
// Game thread. Picks the two residents nearest to the player for a match. False: there are not two free ones close by, or Link Play.
bool start(::Ctx* c);

extern const Feature kBattleFeature;
}  // namespace nxrt::games::pkp::battle
