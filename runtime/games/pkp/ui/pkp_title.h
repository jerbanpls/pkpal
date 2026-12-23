// SPDX-License-Identifier: GPL-3.0-or-later
// Game layer, title screen (pkp_title.cpp): a "Quit Game" key guide next to "(-) Settings"; (+) (Escape) there opens the runtime's
// "Close the game?" prompt. [pkp] title_quit, on by default. A feature of the registry (pkp_game.cpp).
#pragma once
#include "core/pkp_feature.h"

namespace nxrt::games::pkp {

extern const Feature kTitleFeature;
// Main thread: the Quit Game prompt's part layout while the title screen shows it, else 0 (title_quit off, or another screen); mode 2's
// prompt icons give it the close icon (its key guide row is the game's Credits prompt, ui/pkp_touch_feedback.cpp).
uint64_t title_quit_layout();

}  // namespace nxrt::games::pkp
