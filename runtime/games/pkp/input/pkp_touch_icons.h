// SPDX-License-Identifier: GPL-3.0-or-later
// Touch input, the icons mode 2 draws (pkp_touch_icons.cpp): the cells of the baked atlas (input/pkp_touch_icons_data.h, made by
// tools/touch_control_icons.py) and one call that draws a cell on the overlay canvas. Used by the own controls and the prompt glyphs (ui/pkp_touch_feedback.cpp).
#pragma once
#include <cstdint>

#include "nxrt/overlay_canvas.h"

namespace nxrt::games::pkp::touch_icons {

// Atlas cells, in the tool's ICONS order. None: no icon.
enum class Icon : int { Menu, Bag, Jump, PickUp, Emote, Photo, Action, Close, Settings, Info, Favorite, Sort, Confirm, Walk, Run, None };

// Overlay thread: icon centred at x, y in a square of side 2 s (canvas px), white with alpha = coverage, times tint. Nothing for None.
void draw(gfx::OverlayCanvas& c, Icon icon, float x, float y, float s, uint32_t tint);

}  // namespace nxrt::games::pkp::touch_icons
