// SPDX-License-Identifier: GPL-3.0-or-later
// Game layer, native touch: press feedback (pkp_touch_feedback.cpp). A finger that lands on a menu entry, a prompt or a page button
// gets a dark press over that entry at once (a ripple from the finger that fills the entry's shape), before the game reacts, and a
// short vibration (GameHost::haptic); an item dropped on a bag slot by hold-and-drag gets a firmer one. The highlight is drawn by the
// touch feature's overlay layer over the entry's rectangle (writing scale or tint into the entry's pane holds in memory but never shows).
// A prompt pressed by a hold (Drop) also gets the hold's progress arc, and in mode 2 a static ring marking it as a hold.
#pragma once
#include <cstdint>

#include "nxrt/overlay_canvas.h"
#include "play_game.h"
#include "ui/pkp_touch_map.h"

namespace nxrt::games::pkp::feedback {

void install(play::GameHost* host);   // the touch feature's install (in every touch mode)
void remove();
// Main thread. press: the followed menu finger landed on w, with `screen` on top (touch_map::Snapshot); Entry, Prompt and PageButton get the highlight and haptic 1, any other hit
// nothing. release: that finger lifted or its gesture was dropped: the highlight fades out. dropped: a carried item was dropped on a
// slot: haptic 2. frame (every frame, with this frame's top screen): the highlight ends at once when the screen it was pressed on is no
// longer on top.
void press(const touch_map::Where& w, const screens::Top& screen, float u, float v, float aspect);   // u, v: where it landed
void release();
void dropped();
// Main thread: one click of the device's vibrator for a press of the touch-only controls (input/pkp_touch_controls.cpp): strength 1 light, 2
// firmer (Menu's long press). what names the control in the debug log line "touch: click <what>". Nothing when [pkp] touch_haptics is off or the
// game's own rumble is playing (GameHost::haptic).
void tap(int strength, const char* what);
void frame(const screens::Top& top);
// Main thread, the Drop guard's hold (ui/pkp_menu_touch.cpp): hold: a finger holds prompt w (Where::action names it), which is pressed
// once it stayed hold_ns; an arc round the prompt's glyph (a circle of the shape's height round its button icon,
// touch_map::prompt_glyph) fills clockwise from the top over hold_ns in the soft look's accent. hold_end: the hold ended (pressed, lifted,
// slid off, canceled, reset): the arc goes. While touch_mode::visuals() (mode 2) frame also rings the glyph of the drawn Drop prompt
// and of every drawn prompt whose key guide row asks for a hold (touch_map::hold_glyphs; the same circle, the soft look's icon colour:
// "ring = hold").
void hold(const touch_map::Where& w, uint64_t hold_ns);
void hold_end();
// The overlay's presenting thread (Feature::overlay_active / overlay_draw).
bool overlay_active();
void overlay_draw(gfx::OverlayCanvas& c);

}  // namespace nxrt::games::pkp::feedback
