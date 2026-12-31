// SPDX-License-Identifier: GPL-3.0-or-later
// Camera aim (pkp_aim.cpp): ability and tool targets are aimed where the camera looks, not where the character faces. [pkp] camera_aim,
// on by default.
#pragma once
#include "core/pkp_feature.h"

namespace nxrt::games::pkp {

extern const Feature kAimFeature;

namespace aim {

// Native touch (input/pkp_touch.cpp): a finger held on the world aims instead of the camera. Every aim hook takes this ray (origin,
// direction; render/pkp_view_projection.h picture_ray) until clear_pointer, also the aim held for an action that starts meanwhile
// (logged: "camera aim: action N starts aimed by the pointer at cell x,y,z"). Any thread. Only where the hooks aim at all: camera_aim
// on and the follow camera active (outdoors).
void set_pointer(const float origin[3], const float dir[3]);
void clear_pointer();
// Any thread: a target query that ran after the last set_pointer (with another ray) or clear_pointer walked the pointer's ray, and its
// first solid cell is within the aim's reach (1 + camera_aim_reach cells from the character's column); cell = that cell. Recorded by the
// row and reach hooks where they already walk the pointer's ray, so never true where they do not aim: camera_aim off, indoors (no
// follow camera), the game's mouse mode, and while an ability action runs (its hooks read the aim held at its start).
bool pointer_target(int cell[3]);
// Any thread: the local player's object, 0 when none is loaded (the title, a loading screen).
uint64_t player();
// Any thread: the local player is loaded (player() != 0; indoors too, where no follow camera runs).
bool player_live();

// Where the follow camera looks at (a point) and its direction (not normalized), for the local player's object. False indoors, in the
// game's mouse mode and while another camera is active. Game thread.
bool camera_look(uint64_t player, float from[3], float dir[3]);

}  // namespace aim

}  // namespace nxrt::games::pkp
