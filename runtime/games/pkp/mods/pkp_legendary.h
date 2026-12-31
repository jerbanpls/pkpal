// SPDX-License-Identifier: GPL-3.0-or-later
// Legendary Tracker (pkp_legendary.cpp): its row's description says whether a legendary can appear on the next Dream
// Island trip, and with which doll. Setting: Key::LegendaryTracker ([pkp] "legendary_tracker"); single player only.
#pragma once
#include "core/pkp_feature.h"

namespace nxrt::games::pkp::legendary {

extern const Feature kLegendaryFeature;

// The text for now, or null when there is nothing certain to say (Link Play, a Cloud Island, no world). Game thread; valid until the
// next call. Reads memory only: it writes nothing to the game and calls none of its functions.
const char* status();

}  // namespace nxrt::games::pkp::legendary
