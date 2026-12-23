// SPDX-License-Identifier: GPL-3.0-or-later
// Touch input (pkp_touch.cpp): the game played with the touch screen itself, in the touch mode in force (input/pkp_touch_mode.h, [pkp]
// touch_mode, auto on Android, off on a desktop PC): Surfaces works the game's buttons, menus and HUD entries, Full also the world's gestures, Off nothing.
// In Off the game-frame tick skips touch_map::tick too (it makes a guest call on a talk screen and marks screen changes for the kept
// picture). After every swap a finger that lands before the first game-frame tick of the new mode has run is given no gesture (the
// first-tick guard): until then the snapshot and the picture are from before the swap (after Off, from the last tick before it).
#pragma once
#include <cstddef>

#include "core/pkp_feature.h"
#include "play_types.h"

namespace nxrt::games::pkp {

extern const Feature kTouchFeature;
// Main thread: the touch feature's last GameHost::touch_output, "out <lx> <ly> <rx> <ry> held 0x<mask>" (the test probe's "x touch").
void touch_status(char* out, size_t size);
// Main thread, the system's back (play_game.h GamePlay::system_back; on a phone the edge swipe or the back button): B while one of
// player 1's screens is open (a menu, a page, a talk, the title), so it closes the page as the pad's B does; in the world nothing
// (Act::None: the key goes on as before). In every touch mode, Off too.
play::Act system_back();
#if NXRT_TESTTOOLS
// Main thread, test probe ("x creatures"): the characters near the player the world gestures test the finger's ray against, one line
// each, nearest first: "<x> <y> <z> feet <u> <v>" (u, v: their position on the picture as fractions, through the captured render view;
// -1 -1 behind the eye).
void creatures_lines(char* out, size_t size);
#endif

}  // namespace nxrt::games::pkp
