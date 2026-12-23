// SPDX-License-Identifier: GPL-3.0-or-later
// In-game Options (pkp_options.cpp): the PC settings as tabs and rows of the game's own Settings screen. [pkp] options_menu, on by default.
// A feature of the registry (pkp_game.cpp); its frame callback runs the key capture of capture rows (pkp_options_capture.h).
#pragma once

#include "core/pkp_feature.h"

namespace nxrt::games::pkp {

extern const Feature kOptionsFeature;

// Main thread: the row under the cursor is one a tap on the value it shows presses ("Press again"; TabModel::tap_presses).
bool press_row_selected();

}  // namespace nxrt::games::pkp
