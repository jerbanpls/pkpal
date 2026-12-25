// SPDX-License-Identifier: GPL-3.0-or-later
// Game layer, native touch: finger scrolling of a menu list with inertia (pkp_menu_scroll.cpp). ui/pkp_menu_touch.cpp decides that a
// finger scrolls (a vertical drag that landed on a list, touch_map::list_at) and hands its moves here; the list follows the finger
// row by row and keeps going after a flick, slowing down. The list is moved by the game's own cursor: a list with a cursor (the
// shown child list, select::shown_list) gets a direct select of the row that brings the wanted first row into view (the cursor rides
// on the edge row, as with the pad; selects only, never A); a page with no cursor (the PC's environment details) gets paced d-pad up /
// down pulses. Logs under "touch": "menu scroll: ...".
#pragma once
#include <cstdint>

#include "play_game.h"
#include "ui/pkp_touch_map.h"

namespace nxrt::games::pkp::menu_scroll {

// Main thread. start: the finger, at canvas y (pixels, y down) at time now_ns (its landing), begins scrolling list s, read from the
// snapshot of its landing; move: it is at canvas y now; lift: it lifted (a fling when it moved fast enough in its last 80 ms); stop:
// ends a scroll or a fling (why: the log).
void start(const touch_map::Scroll& s, const touch_map::Snapshot& snap, float y, uint64_t now_ns);
void move(float y, uint64_t now_ns);
void lift(uint64_t now_ns);
void stop(const char* why);
// A new finger landed, or the scroll has nothing more to ask: a list in the smooth mode (ui/pkp_smooth_scroll.h) eases to a whole
// row first (the scroll stays active until it has), any other list stops now as stop does.
void settle(const char* why);
bool active();   // a finger scrolls or a fling runs
// Main thread, once a frame (after the gestures): moves the list toward the wanted first row; stops at either end, when the fling
// slows down, or when the top screen is no longer the list's.
void frame(play::GameHost* host, const touch_map::Snapshot& snap, uint64_t now_ns);

}  // namespace nxrt::games::pkp::menu_scroll
