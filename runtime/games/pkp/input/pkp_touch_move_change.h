// SPDX-License-Identifier: GPL-3.0-or-later
// Game layer, touch mode 2: the game's own move change, run for the Move control's swipe and pills (pkp_touch_move_change.cpp): L held,
// the move wheel's slot picked by the d-pad, L let go, or the game's direct switch. Main thread; its bits go out with the controls' (touch_controls::held).
#pragma once
#include <cstdint>

namespace nxrt::games::pkp::touch_move_change {

// To the previous (dir -1) or next (1) learned move: directly (D-left / D-right) when the HUD pouch is not always displayed, else by
// the wheel (short when the wheel was seen before). One change at a time; one asked meanwhile is queued, a further one dropped (logged).
void start(int dir, uint64_t now);
void pouch_seen(uint64_t now);       // every frame the HUD pouch is in a current picture (the direct path waits for it to be gone)
uint64_t step(uint64_t now);         // every frame: the Act bits the change holds now (0 when none runs)
void stop(const char* why);          // the change under way and a queued one press nothing more (logged with why when one ran)
bool running();                      // a change runs or is queued

}  // namespace nxrt::games::pkp::touch_move_change
