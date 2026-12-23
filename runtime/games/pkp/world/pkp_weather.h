// SPDX-License-Identifier: GPL-3.0-or-later
// Game layer: the Cheats tab's weather (pkp_options_cheats.cpp): holds one weather until the player gives it back to the game.
#pragma once
#include "ui/pkp_cheats.h"

namespace nxrt::games::pkp::weather {

enum class Kind : uint8_t { Game, Clear, Rain };   // Game: the game's own weather

cheats::Result set(::Ctx* c, Kind k);
Kind held();   // the weather that is locked now, by set() or by the game
bool ours();   // set() locked it in this run: else it may be the story's, or was held when the save was written

}  // namespace nxrt::games::pkp::weather
