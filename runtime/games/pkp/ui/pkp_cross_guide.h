// SPDX-License-Identifier: GPL-3.0-or-later
// Game layer, the cross key guide (pkp_cross_guide.cpp): the prompt beside the player, the action's button large with the other
// three face buttons faint around it. The game draws the four where they sit on a Switch pad; with an Xbox layout ([pad] label_abxy) or
// remapped face buttons ([padmap]) they sit elsewhere on the player's pad, and this module draws them there: the same pad buttons the
// prompt icons show (pkp_kbm.cpp), each at its own place.
// A feature of the registry (pkp_game.cpp).
#pragma once

#include "core/pkp_feature.h"
#include "play_types.h"

namespace nxrt::games::pkp {

extern const Feature kCrossGuideFeature;
// Any thread: the game's button for the cross's action, from the set the game last stored (A, Y or X; before this module's change of
// set for a pad's places), Act::None before the first fill. The cross is refilled every frame while it shows; read it while it is
// drawn (touch: a tap on the cross presses it).
play::Act cross_button();

}  // namespace nxrt::games::pkp
