// SPDX-License-Identifier: GPL-3.0-or-later
// Game layer: a tap or pointer movement on a slot of the game's wheel screens (pkp_wheel_touch.cpp). The emote wheel (D-down) and the move
// wheel (L held) are screen class 0xd8 with their slots in layout::kLayMoveWheel; they have no cursor the walk could read (ui/pkp_menu_walk.h
// found no selector of their size). The pad picks a slot by direction: the left stick (or the d-pad) toward it highlights it, the
// highlight stays when the stick is let go, and A confirms (the emote plays, the wheel closes). A tap does the same: the left stick
// toward the slot from the ring's centre, let go, then A.
#pragma once
#include <cstdint>
#include <vector>

#include "ui/pkp_menu_picture.h"
#include "play_types.h"

namespace nxrt::games::pkp::wheel_touch {

// The wheel's ring in a picture (canvas pixels): its distinct slots' centre (the mean of the slot centres), their mean distance from
// it, a slot's width and how many slots. False when the panes hold no wheel (fewer than 3 distinct slots, or more than the wheels have).
struct Ring { float cx = 0, cy = 0, radius = 0, slot = 0; int n = 0; };
bool ring(const std::vector<menu_picture::Pane>& panes, Ring* r);

// Main thread: pane (touch_map::Where::pane of an Unmapped hit) is a slot of a wheel in the current picture: the sequence starts
// (replacing one under way; its steps are timed from the next output), logged "wheel touch: ...". False (nothing started) for any
// other pane.
bool start(uint64_t pane);
// Main thread, once a frame before the touch output: while a sequence runs, the left stick it holds (lx, ly: + = right and up) and the
// held buttons it adds (1 << Act); nothing changed while none runs. It ends when the top screen is no longer the one it started on.
void output(uint64_t now_ns, float* lx, float* ly, uint64_t* held);
void stop();   // main thread: the sequence under way presses nothing more
// Main thread: hovering selects a wheel button with a brief stick direction; clicking that button confirms it.
void mouse_frame(const std::vector<menu_picture::Pane>& panes, float x, float y, bool pointer_shown, bool click,
                 float* lx, float* ly, play::Act* press);
void mouse_stop();

}  // namespace nxrt::games::pkp::wheel_touch
