// SPDX-License-Identifier: GPL-3.0-or-later
// Touch input, the stick and the camera (pkp_touch_move.cpp): the floating left stick of touch mode Full (and a tap on a creature in
// its zone), the camera from a world finger's drag in both touch modes and from photo mode's look, smoothed into the right stick, and
// the camera keys ([pkp] touch_camera_speed / _invert_x / _invert_y). Main thread.
#pragma once
#include "input/pkp_touch_world.h"

namespace nxrt::games::pkp::touch_move {

// The floating stick of mode 2. Its area (a landing there is the stick): this much of the picture's width from the left edge, and below this
// much of its height (above it is the world: the camera, residents).
constexpr float kStickZoneU = 0.36f, kStickTop = 0.47f;
constexpr float kStickRadiusMm = 6.5f;       // full deflection
constexpr float kStickDead = 0.18f;          // of the radius
constexpr float kRunAt = 0.92f;              // deflection from which the run button is held

void install(play::GameHost* host);   // the host the stick zone's tap pulses through (null at remove)
void camera_keys();                   // the camera keys, read again when the settings' generation moved (logged)
// Full: a landing in the stick zone is the stick; one whose ray meets a creature also takes a tap as A (t->a_tap).
bool stick_landing(const play::Finger& f, touch_world::Track* t);
void stick_finger(touch_world::Track& t, const play::Finger& f, touch_world::Out& o);
// Every frame past the fingers (any touch mode but Off): mode 2's run button from the stick's deflection, pressed and let go only after
// a sustained time past its thresholds and held at least a minimum, so it is never a tap (logged: the thresholds once, each press and
// let go). Not live (a screen or a load): let go at once, the minimum hold overridden. Outside mode 2 it only forgets its state.
void run_frame(bool m2, bool live, uint64_t now, touch_world::Out& o);
// The camera from a world finger that moved: the right stick by its speed since the previous frame (pu, pv).
void camera_drag(const touch_world::Track& t, const play::Finger& f, float pu, float pv, float dt, touch_world::Out& o, bool flip_vertical = false);
// Touch mode Surfaces: the camera once the finger moved past the slop, nothing else (a tap is logged).
void surfaces_finger(touch_world::Track& t, const play::Finger& f, float pu, float pv, float dt, touch_world::Out& o);
// Touch mode Full outside mode 2 (auto with no pad counted, or the setting full with a pad): upstream's stick and world finger. The
// stick: a landing left of full1::kStickMargin (of the width), its travel a fraction of the height, B held at the edge; the world finger: A
// on a tap (not beside the stick zone, not when A is on a prompt), ZR held after a still hold with the aim on the finger's ray, the
// camera once it moved.
bool stick_landing_full1(const play::Finger& f);
void stick_finger_full1(touch_world::Track& t, const play::Finger& f, touch_world::Out& o);
void world_finger_full1(touch_world::Track& t, const play::Finger& f, float pu, float pv, float dt, uint64_t now, touch_world::Out& o);
void photo_look(float vx, float vy, touch_world::Out& o);   // photo mode's look (picture heights per second) as the camera
// The right stick from the drag's speed, smoothed, and lifted past the dead zone (photo: the photo camera's) so a slow drag still turns.
void camera(const touch_world::Out& o, bool photo, float* rx, float* ry);
void stop_camera();                   // the smoothing dropped
void reset();                         // feature removed: the smoothing and the keys' generation dropped

}  // namespace nxrt::games::pkp::touch_move
