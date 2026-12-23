// SPDX-License-Identifier: GPL-3.0-or-later
// Game layer, touch mode 2: when the port's own controls are shown (pkp_touch_visibility.cpp), the rule and its fade. The tick's rule
// (game thread: the world up, the player loaded, no input lock) and the game's own HUD (main thread: the move HUD, the HUD pouch or the
// interaction cross in a current picture), so the controls live and die with the game's HUD. input/pkp_touch_controls.cpp
// asks it each frame and draws with its alpha.
#pragma once
#include <cstdint>

namespace nxrt::games::pkp::touch_visibility {

void tick(bool world);   // game thread: world = no screen on player 1's stack and the player live; reads the input lock, published
// Main thread, every frame of a touch mode: the HUD parts in a current picture this frame (move HUD, pouch, cross); decides the rule
// (logs "touch controls: shown / hidden (<why>)" on a change) and steps the fade.
void frame(uint64_t now, bool move_hud, bool pouch, bool cross);
void reset();    // main thread: nothing drawn (visuals() off): hidden at once, the HUD rule starts over when frame() runs again
bool on();       // any thread: the rule's answer at the last frame (the fade's target)
bool real_hide();   // any thread: the game's HUD absent kRealHideNs in fresh pictures (a load, a fade; not a stall)
bool world();    // any thread: the tick's rule alone at the last tick (the world up, the player loaded, no input lock)
float alpha();   // any thread: the fade, 0 hidden .. 1 shown
// Any thread: moves on while the player object is unloaded (quit to the title, a world reload) and stays put while it is loaded, so an
// unchanged value means the same load.
uint32_t loads();

}  // namespace nxrt::games::pkp::touch_visibility
