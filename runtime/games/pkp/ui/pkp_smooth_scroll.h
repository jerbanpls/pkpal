// SPDX-License-Identifier: GPL-3.0-or-later
// Game layer, native touch: a menu list whose slide the finger scrubs (pkp_smooth_scroll.cpp). The game moves a list one row at a time
// by playing a layout animation (the slide of one row); this module sets that animation's frame itself, every game frame, from the
// wanted first row F (a float), so the rows follow the finger and a fling glides. Cursor lists whose selector has animations
// (Settings; the challenge cards and the Shop by the same checks). Anything it cannot verify falls back (phase Failed): the caller
// (ui/pkp_menu_scroll.cpp) then scrolls by row steps as before. Logs "touch: smooth: ..." lines (probe format in the .cpp).
#pragma once
#include <cstdint>

#include "core/pkp_feature.h"
#include "ui/pkp_screens.h"

namespace nxrt::games::pkp::smooth_scroll {

extern const Feature kSmoothScrollFeature;

enum class Phase { Idle, Pending, Active, Rest, Failed };

// Main thread: a finger scroll starts on the list whose cursor selector is `sel` (the touch map's snapshot) on `screen`. pitch: the
// list's row pitch (canvas px); first_row: the game's first row; f: the wanted first row. False: not supported.
// A call while the same list is still armed (a new finger on a moving list) keeps its state.
bool begin(screens::Kind kind, uint64_t screen, uint64_t sel, float pitch, int first_row, float f);
// Main thread, every frame: the wanted first row and the finger's canvas y (for the probe log only).
void set_target(float f, float finger_y);
// Main thread: F is a whole row now: put the list at rest on it (the phase becomes Rest when done).
void request_rest();
// Main thread: the phase the game thread reached (Pending until its next frame tick has checked the selector).
Phase phase();
// Main thread: the scroll ended or was stopped: the list is put at rest on the nearest row by the next tick when it is not.
void end(const char* why);

}  // namespace nxrt::games::pkp::smooth_scroll
