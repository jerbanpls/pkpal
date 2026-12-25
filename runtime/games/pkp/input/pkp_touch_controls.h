// SPDX-License-Identifier: GPL-3.0-or-later
// Game layer, touch mode 2 (Full, no pad): the port's own on-screen controls, drawn over the picture on foot (pkp_touch_controls.cpp).
// Menu, Bag, Jump, Pick Up, Action, Sprint, Emote and Photo are round buttons in the soft look (the game's own HUD language:
// off-white discs, purple-grey ink, a soft shadow), sized in millimetres and anchored to the picture's edges, so a thumb finds them
// at the same place on every screen shape (input/pkp_touch_layout.h, with the player's own places). Move is the
// game's own HUD widget: here its circle (13 mm on the move wheel's centre) for the layout, and a pill with a triangle at each end of
// its swipe zone that changes to the previous / next move on a tap.
// Threads: tick on the game thread, frame and hit on the main thread, overlay_* on the presenting thread, which reads only what the
// others published. A control takes the finger that lands on it until the lift, wherever it slides (input/pkp_touch.cpp Side::Own). Shown while visuals() (touch mode Full, no pad) and the world is up (no screen on player 1's stack, the player
// loaded, the character not input-locked: talks, cutscenes, photo mode, loads) and the game draws its own HUD (loads, fades, give-item,
// events hide it), faded in and out.
#pragma once
#include <cstddef>
#include <cstdint>

#include "input/pkp_touch_layout.h"
#include "nxrt/overlay_canvas.h"
#include "play_game.h"
#include "play_types.h"

struct Ctx;

namespace nxrt::games::pkp::touch_controls {

using touch_layout::Circle;
using touch_layout::Id;

// Play mode's settings in force (install, every change): the frame rate counter shown in the top right corner ([fps] show, corner =
// top_right) would cover Menu there, so Menu takes the top left slot the counter's default corner keeps free.
void settings(const play::Settings& s);
// game thread, mode 2 only (returns at once outside it): visibility (world, input lock), published
void tick(::Ctx* c, uint64_t base, bool world);
// Main thread, every frame of a touch mode: publishes the move wheel's rectangle and the cross's presence, decides the HUD rule (logs
// "touch controls: shown / hidden (<why>)" on a change) and steps the fade. Tells the app on a change (host->app_message what 3 =
// 0x8103): 0 mode 2 off (its menu button as before), 1 the controls hidden (its menu button hidden too; sent again every second, the
// app shows the button after 3 s with none), 2 shown or `title` (the title is the top screen: the button at 7 mm).
void frame(play::GameHost* host, uint64_t now, bool title);
// Main thread: the canvas rectangles (x0, y0, x1, y1) of the controls' circles as drawn now (none while not visible() or before a draw).
size_t canvas_rects(float (*out)[4], size_t max);
bool visible();                // any thread: visuals(), the last tick's visibility and the game's HUD drawn (the fade's target)
bool move_hud(float out[4]);   // any thread: the move wheel's centre button (canvas px) at the last frame, false when the game does not draw it
float mm_per_height();         // any thread: picture height in mm at the last draw or set_picture_mm (64 before either, and on a desktop)
// Main thread: the picture's height in mm a finger carries (play::Finger::height_mm; 0 unknown, ignored), so the world gestures' mm hold
// while the controls are not drawn (forced Full with a pad).
void set_picture_mm(float mm);
// Main thread: the control whose circle holds the point (u, v of the picture, aspect = w / h), -1 for none or while not drawn (one fading
// out after visible() went false is still hit: input/pkp_touch.cpp gives that finger to nothing). Id::Move:
// its circle plus the swipe zone (26 x 13 mm centred on it, cut back at the HUD pouch, its ends the previous / next pills), only while the
// game draws the move HUD; the other circles win over it.
int hit(float u, float v, float aspect);
// The button the game's lookup gave for an action at the last tick (any thread): refreshed every 30 game ticks and at the first for
// the actions of the controls (Action 6, Jump 3, Menu 4, Run 55, Pick Up 153, Bag 159, use move 1, change moves 246,
// previous / next move 142 / 143); before a lookup, or for another action, the Switch default (A, R, Plus, B, Y, X, ZR,
// L, D-left, D-right; a d-pad answer keeps the default). Outside mode 2 always the default.
play::Act effective(uint16_t action);
// Main thread, every frame for each finger that owns `id` (fresh: its first frame; moving, lifted or canceled): the control is held
// while any of them is down. A lift earlier than kMinPressNs after the landing keeps the bit until then; a canceled finger releases at
// once (unless another is still down). Menu presses at the lift of a tap, and a 0.5 s hold presses the right stick click once instead
// (an arc fills round Menu meanwhile). Logs "own: <name> -> <btn> down" / "up".
void press(Id id, const play::Finger& f, uint64_t now, bool fresh);
uint64_t held(uint64_t now);   // main thread: the Act bits the controls hold this frame (and ends the minimum tails that ran out)
void release_all(const char* why);   // main thread: every bit and tail dropped; logs "own: release all (<why>)" when any was held
bool changing_move();               // main thread: a swipe's move change (L, the wheel, its slot) is running
// Any thread: the Sprint button is on (the default): the left stick pushed to its edge holds Run (input/pkp_touch_move.cpp run_frame); off: the edge is only a full push. A tap on Sprint flips it.
bool sprint_enabled();
// Main thread, every frame: the stick (input/pkp_touch.cpp, touch mode Full) is on, its centre u0, v0 and the finger u, v (picture
// fractions). Drawn while visible(), only with a thumb on it: a soft ring where the thumb landed, the knob on the thumb (it stops at the
// stick's travel) and a leaf outside the ring that points the way the thumb pushes (in the accent while the push runs).
void set_stick(bool on, float u0, float v0, float u, float v);
bool overlay_active();         // presenting thread
void overlay_draw(gfx::OverlayCanvas& c);
#if NXRT_TESTTOOLS
// Main thread, test probe ("x m2 where"): newline-separated lines "<name> <x> <y> <diameter> px" per circle in picture pixels, "rect swipe
// x0 y0 x1 y1" (Move's swipe zone), "rect prev|next x0 y0 x1 y1" (Move's pills, each only when it fits), then "rect <pouch|move|bubble|prompt i> x0 y0 x1 y1" (picture pixels) per world rectangle and
// prompt frame, then "visible <0|1> px_per_mm
// <p> fade <0..1>" (the picture's size and px per mm are those of the last draw: none before one, and the circle lines are left out).
void where_line(char* out, size_t size);
#endif

}  // namespace nxrt::games::pkp::touch_controls
