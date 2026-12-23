// SPDX-License-Identifier: GPL-3.0-or-later
// Touch input, mode 2: the camera distance by a two-finger pinch in the world (pkp_touch_pinch.cpp). Once the spread changed by
// kPinchMm a pinch takes one step: in = nearer, out = farther, by the game's camera distance press (the right stick click), only where
// the game's prompt list flags that the click changes the distance; which way each click goes is learned from the distance read
// before and after it. The two fingers are input/pkp_touch.cpp's Side::Pinch tracks. Main thread.
#pragma once
#include <cstdint>

#include "play_game.h"

namespace nxrt::games::pkp::touch_pinch {

void install(play::GameHost* host);   // the host the click pulses through (null at remove)
// Every frame of mode 2: the player is loaded (a load's distance is read and logged once it settled; a click's effect is read).
void tick(uint64_t now, bool player_live);
// Every frame two pinch fingers are down: their spread in mm. The first call of a pinch takes it as the start.
void spread(float mm, uint64_t now);
// Fewer than two pinch fingers: the pinch is over (a new one starts at the next spread).
void end(uint64_t now);
// A second finger made a pinch with the world finger `first` (camera: it was turning the camera): logged, rate-limited.
void joined(uint64_t first, bool camera, uint64_t second, uint64_t now);
// Logs (rule 8, tag "touch"): "world touch: pinch: finger ...", "pinch: start", "pinch: out|in ...: d -> t, n click(s) | one learning
// click | no click, <why>", "pinch: click sent", "pinch: end", "pinch: camera distance at load", "pinch: after the click / step ...",
// "pinch: ... links forgotten"; join, start, end and no click are rate-limited with a count of the lines left out.
// A right stick click sent by another control (Menu's long press: indoors a camera distance step, outdoors beside a home the habitat
// area): the distance is read kCheckNs later and the remembered one follows it.
void observe_click(uint64_t now);
void reset();                         // feature removed, a swap (Off too): the pinch and a step under way dropped (the links kept)

}  // namespace nxrt::games::pkp::touch_pinch
