// SPDX-License-Identifier: GPL-3.0-or-later
// Game layer, touch mode 2: the game's own key guide prompts drawn larger (pkp_prompt_scale.cpp). Every pane of a key guide part (its
// frame, pill, glyph and label) is scaled with its row as one unit, about the row's outer edge, so neighbours keep their gaps and the
// row stays flush where the game aligns it; the touch map reads the scaled rectangles from the draw records (its hit areas, thumb
// margins, Drop's own frame and the press highlight follow with no change there), and only the pill's transparent edge asks scale_of.
#pragma once

#include <cstdint>

#include "core/pkp_feature.h"

namespace nxrt::games::pkp::prompt_scale {

// A feature of the registry (pkp_game.cpp): before the menu feature, so its pane draw hooks run before the menu's draw records are
// taken at the same sites; a key guide client, so before key_guide.
extern const Feature kPromptScaleFeature;

// Any thread: the scale the pane was last drawn at (1 for a pane of no scaled row, or one not drawn lately). The touch map's pill
// shape takes the window sprite's transparent edge times it.
float scale_of(uint64_t pane);

}  // namespace nxrt::games::pkp::prompt_scale
