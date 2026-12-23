// SPDX-License-Identifier: GPL-3.0-or-later
// Game layer, the mouse in the game's menus (pkp_menu.cpp): hovering directly selects mapped entries and uses the cursor walk for
// unmapped entries; left click activates entries and mapped prompts, right click and the wheel are menu bindings (pkp_data.cpp). A feature of the registry; its frame answers
// are wired into play mode's GamePlay table by pkp_game.cpp.
#pragma once
#include <cstddef>
#include <cstdint>

#include "core/pkp_feature.h"
#include "play_game.h"

namespace nxrt::games::pkp {

extern const Feature kMenuFeature;
void menu_frame(bool menu_up, const play::mm::Geometry& g, play::MenuInput* out);  // main thread, once per frame
bool menu_over_value();                                             // the pointer is over a slider: the wheel steps it
bool menu_active();                                                 // the menu hooks saw an active pointer this frame
bool menu_in_game(bool in_game);                                    // main thread, once per frame before the context: a menu is up over play

}  // namespace nxrt::games::pkp
