// SPDX-License-Identifier: GPL-3.0-or-later
// Game layer, native touch: the carried item follows the finger (pkp_touch_drag.cpp). While a bag or storage box carry made by
// touch is under way (hold on a slot, then drag), the game's own drawing of the carried stack is moved under the finger, pixel by
// pixel: the quads of its panes are built where the finger is (the quad builder's mid hook, layout::kQuadGeometry), so the item's
// real icon follows, drawn by the game. Where it drops is still the game's: the drop on the slot under the lift selects that slot and
// presses X (ui/pkp_menu_touch.cpp).
#pragma once

#include "core/pkp_feature.h"

namespace nxrt::games::pkp::touch_drag {

void install(const FeatureInstall& in);   // the touch feature's install: the quad hook
void remove();
// Main thread, every frame of a carry under way by touch: the finger is at canvas (x, y) (1920 x 1080 UI plane, y down). The carried
// stack is looked up in the kept picture; with none (not carried yet, or not drawn) nothing moves.
void follow(float x, float y);
void stop();   // the carry ended or was dropped: the stack is drawn where the game puts it
// Game-frame tick: the bag's carry state (it reads layout::kBagCarrying), so a stale follow never moves anything after a drop; once the
// follow ends it puts the count's own place back.
void tick(bool carrying);

}  // namespace nxrt::games::pkp::touch_drag
