// SPDX-License-Identifier: GPL-3.0-or-later
// Game layer, the touch modes: what a finger does on the game's menus and on the world HUD's own entries (pkp_menu_touch.cpp). A tap
// sets the game's selection to the touched entry (ui/pkp_select.h) and confirms it where the screen's entries have one action; prompts
// and page buttons press their button; a tap outside a menu's panels is Back; a horizontal swipe is L / R; hold and drag moves an item
// in the bag. The entry under the finger comes from ui/pkp_touch_map.h, the game's own selection is the only truth.
#pragma once
#include <cstddef>
#include <cstdint>

#include "play_game.h"
#include "ui/pkp_touch_map.h"

namespace nxrt::games::pkp::menu_touch {

void install();   // the touch feature's install (in every touch mode)
// Main thread, once a frame: the fingers of GameHost::fingers (n of them) that landed on the menu side (input/pkp_touch.cpp owns which
// side each finger is on), landed[i] true in the frame finger i was first reported, at play mode's clock now_ns (FrameLimiter::now_ns,
// the clock of Finger::down_ns), with the touch map's snapshot of this frame (one read for the whole frame: nothing pressed in a frame
// reaches the game before its next tick). Presses go through host->pulse. Called every frame, also with n = 0 (the steps and the walk
// run on).
void frame(play::GameHost* host, const touch_map::Snapshot& snap, const play::Finger* f, const bool* landed, size_t n, uint64_t now_ns);
// Main thread: the gesture under way, the steps not run yet (a select asked and not run is cancelled, select::cancel) and a walk under
// way are dropped (nothing more is pressed for them); a finger still down stays ignored until it lifts (it never shows as landed
// again). A bag hold-drag whose item the bag reads as carried (the finger still down, or its drop not run yet) ends with one B
// through host (the item goes back), as a canceled finger's carry does; snap: the caller's snapshot of this frame (the carry is read
// there). host and snap null (the feature's remove): no press.
void reset(play::GameHost* host, const touch_map::Snapshot* snap);
// Main thread, after frame: the buttons a finger kept on a hold prompt holds down now (one bit per action, 1 << Act), for
// GameHost::touch_output.
uint64_t held();

}  // namespace nxrt::games::pkp::menu_touch
