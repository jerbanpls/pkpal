// SPDX-License-Identifier: GPL-3.0-or-later
// Game layer, the touch modes: in Full the world's bottom-left prompt list (Bag, Menu) is held shown (pkp_touch_guide.cpp), so the two
// screens a finger needs most are always reachable. The game hides the list for a few seconds after every walk or action. In mode 2
// (touch_mode::visuals(): Full, no pad) the port's own controls do that job: the list is held hidden instead, and the handy bag row
// drops the move change and take-out prompts (the move HUD swipe and the selected pouch slot do them).
#pragma once
#include <cstdint>

struct Ctx;

namespace nxrt::games::pkp::touch_guide {

// None: the game shows and hides the list as its own (Surfaces); Shown: held shown (Full with a pad); Hidden: held hidden (visuals()).
enum class Hold { None, Shown, Hidden };

// Game-frame tick only, touch mode not Off. world: no screen on player 1's stack and the player loaded (the touch map is told whether
// the list reads shown; never while Hidden).
void tick(::Ctx* c, uint64_t base, bool world, Hold hold);
// At the touch feature's install (before the key guide feature's): the key guide client that drops the two handy row entries.
void install();
// Any thread: whether the right stick click changes the camera distance here, at the last tick in the world (-1 with no world or no
// player): the game's own source of the prompt list's flag (layout::kPromptListCamera), the player's zone test
// (layout::kPlayerInZone), called every kZoneTicks ticks, since the flag goes stale while mode 2 holds the list hidden. The flag and
// the test are logged on each change.
int camera_flag();

}  // namespace nxrt::games::pkp::touch_guide
