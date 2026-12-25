// SPDX-License-Identifier: GPL-3.0-or-later
// Game layer, touch mode 2: the editor of the round controls' places and sizes (pkp_touch_edit.cpp), opened from the app's touch menu
// (Edit layout, input/pkp_touch_mode.cpp). While it is active every finger goes to frame() and nothing reaches the game; the result is
// kept by input/pkp_touch_layout.h ([pkp] touch_layout).
#pragma once
#include <cstddef>
#include <cstdint>

#include "input/pkp_touch_layout.h"
#include "nxrt/overlay_canvas.h"
#include "play_game.h"

namespace nxrt::games::pkp::touch_edit {

// Main thread. snap: a dragged button's centre lands on a grid (the app's own editor has the same switch; a change made here is told to the
// app, which keeps it). Ignored outside mode 2.
void begin(play::GameHost* host, bool snap, uint64_t now);
void end(const char* why, uint64_t now);
void frame(const play::Finger* f, size_t n, uint64_t now);   // main thread, every frame while active()
bool active();        // any thread
uint64_t ended_ns();   // main thread: when it last closed (0 never): a finger that landed before presses nothing until it lifts
// Presenting thread, over the controls drawn at `at` (picture heights): the grid, each button's outline, the bar and the hint.
void draw(gfx::OverlayCanvas& c, const touch_layout::Circle at[touch_layout::kIds]);

}  // namespace nxrt::games::pkp::touch_edit
