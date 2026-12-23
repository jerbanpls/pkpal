// SPDX-License-Identifier: GPL-3.0-or-later
// Game layer: the cursor walk for touch and mouse menu navigation (pkp_menu_walk.cpp). The game's selection is stepped to the requested
// entry with the d-pad, one step at a time, reading after each step where it went; a requested button is pressed only once the game's own
// selection is on that entry. When that cannot be established the walk stops and presses nothing.
#pragma once
#include <cstdint>
#include <vector>

#include "ui/pkp_menu_picture.h"
#include "play_types.h"

namespace nxrt::games::pkp::menu_walk {

void install();   // the touch feature's install (in every touch mode)
// Main thread: walk to entry pane `pane` (a pane of the touch map's current picture, touch_map::Where::pane of an Unmapped hit), then
// press `then`. False (nothing started, logged) when no list or no way to read the selection is found. Replaces a walk under way.
bool start(uint64_t pane, play::Act then);
// Main thread, once a frame: the button to press this frame (a d-pad step or `then`), Act::None while waiting or when no walk runs.
play::Act step();
// The menu pointer (menu_frame): hover starts or retargets a walk that advances independently of touch mode; click activates only after
// the hovered entry is selected. Pass pane=0 when not over an entry, and hover=true only on pointer movement or when the menu opens.
play::Act pointer_frame(const std::vector<menu_picture::Pane>& panes, const std::vector<menu_picture::Layout>& layouts, uint64_t pane, bool hover,
                        bool click);
play::Act step_pointer(const std::vector<menu_picture::Pane>& panes);
void stop();   // main thread: the walk under way presses nothing more
void stop_pointer();   // stop only a mouse walk (a touch walk, if any, is left alone)
#if NXRT_TESTTOOLS
void set_dry_run(bool on);   // test probe: a walk that reaches its entry logs `then` and presses nothing
#endif

}  // namespace nxrt::games::pkp::menu_walk
