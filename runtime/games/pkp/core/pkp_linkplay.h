// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
// Game layer, Link Play "Interact everywhere" ([pkp] link_interact_everywhere, off by default): in the story areas the players of a Link Play
// session get Palette Town's permissions (use moves and items, pick up, place, build) instead of only watching. Every player of a session
// needs the same setting: it goes out as the ldn session variant (services_api.h ldnapi), and a player with another one is refused on joining.
#pragma once
#include "core/pkp_feature.h"

namespace nxrt::games::pkp {

// install registers the hook when the option is on; the first frame checks the loaded game and arms the hook or removes it.
extern const Feature kLinkplayFeature;

}  // namespace nxrt::games::pkp
