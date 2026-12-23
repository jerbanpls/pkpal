// SPDX-License-Identifier: GPL-3.0-or-later
// Game layer: the unlock and complete buttons of the Cheats tab (pkp_options_cheats.cpp). Each changes only what the game's own data tables
// show as real, uses the game's own function where it has one, and refuses as every cheat does (cheats::save).
#pragma once
#include "ui/pkp_cheats.h"

namespace nxrt::games::pkp::unlocks {

using cheats::Result;

Result recipes(::Ctx* c);        // learns every recipe
Result items(::Ctx* c);          // marks every item as obtained in the item list; nothing goes into the bag
Result moves(::Ctx* c);          // learns every move and its extras
Result emotes(::Ctx* c);         // learns every emote
Result photo_styles(::Ctx* c);   // unlocks every photo frame and filter
Result catalogue(::Ctx* c);      // creatures, habitats and dishes: every entry
Result friendship(::Ctx* c);     // the creatures nearby that the player has met, to their highest friendship

}  // namespace nxrt::games::pkp::unlocks
