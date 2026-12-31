// SPDX-License-Identifier: GPL-3.0-or-later
// Game layer, the PC features of play mode (pkp_play.cpp): native render resolution, frame rates above 60 at the right game speed,
// the raw mouse camera, the Joy-Con 2 mouse mode key. A feature of the registry (pkp_game.cpp); the display answers below go into play
// mode's GamePlay table there.
#pragma once
#include <cstdint>

#include "core/pkp_feature.h"
#include "play_game.h"

namespace nxrt::games::pkp {

extern const Feature kPlayFeature;
play::DisplayLive play_display_live();
int play_ui_canvas_width();    // logical layout-camera width; the authored 1920 when no UI override is active
int play_ui_canvas_height();   // logical layout-camera height; the authored 1080 when no UI override is active
// The game's scale of its authored 1920x1080 layouts on that camera: it fits them to the canvas, so every pane's world matrix is the
// authored one times min(width / 1920, height / 1080) (1 on 16:9 and on the PC's wide / tall canvases, which keep 1920 or 1080;
// 0.896 on a 21:9 phone screen).
float play_ui_layout_scale();
uint32_t play_display_calls();
bool play_world_live();    // the follow, room or look-around camera updated within the last second: the player is in the world (not the title)
bool play_photo_live();    // the photo camera took look input within the grace time ([pkp] camera_grace_ms): photo mode, in play

}  // namespace nxrt::games::pkp
