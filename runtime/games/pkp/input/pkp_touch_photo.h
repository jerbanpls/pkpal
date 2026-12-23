// SPDX-License-Identifier: GPL-3.0-or-later
// Touch input, photo mode's gestures (pkp_touch_photo.cpp): the fingers on photo mode's picture that are not on one of its buttons or
// prompts (input/pkp_touch.cpp gives them the photo side). One finger moving looks around (the finger's speed, which the caller turns
// into the right stick as the world camera does); two fingers pinch: spreading holds ZR (zoom in), closing holds ZL (zoom out), the
// look paused while two are down and until every finger lifted. A tap presses nothing (no shutter by accident: the shutter is its
// button). Main thread.
#pragma once
#include <cstddef>
#include <cstdint>

#include "play_game.h"

namespace nxrt::games::pkp::touch_photo {

struct Out {
    bool looking = false;   // one finger moves: vx, vy its speed in picture heights per second (x right, y down)
    float vx = 0, vy = 0;
    uint64_t held = 0;      // ZR / ZL bits while a pinch spreads / closes
};

// The photo-side fingers of this frame (down ones, and once each one that lifted); any id it held that is not among them is gone.
void frame(const play::Finger* f, size_t n, float dt, Out* o);
void reset();   // every gesture ends (a screen change, a touch mode swap)

}  // namespace nxrt::games::pkp::touch_photo
