// SPDX-License-Identifier: GPL-3.0-or-later
// Touch input, the world finger in touch mode Full (pkp_touch_world.cpp): the aim's pointer on its ray, a tap (the move on a block in
// reach, A on the cross or a creature), the marker and the continuous hold, the characters near the player its ray is tested against,
// and the interaction cross it lands on. Also the finger record input/pkp_touch.cpp keeps for every finger (Track) and what the world
// fingers press in a frame (Out), shared with the stick and the camera (input/pkp_touch_move.h). Main thread, except capture().
#pragma once
#include <cstddef>
#include <cstdint>

#include "play_game.h"

namespace nxrt::games::pkp::touch_world {

constexpr uint64_t kMs = 1000000;
// Full's world fingers and stick: a tap is lifted within kTapFullNs and kSlopMm of its landing (not shorter than kMinTapNs by its own
// times: a phantom contact); kSlopMm moved is the camera
constexpr float kSlopMm = 3.f;
constexpr uint64_t kTapFullNs = 250 * kMs;

// Dead: no gesture (a third world finger, or one whose gesture a screen change ended); Edge: no gesture, landed in the edge band;
// Grown: in the world on a prompt's grown thumb margin, undecided: a tap there is the prompt, anything else its `fallback` side;
// Pinch: mode 2, one of the two world fingers of a pinch (input/pkp_touch_pinch.h)
enum class Side { Menu, Stick, World, Dead, Edge, Grown, Photo, Own, Pinch };
const char* side_name(Side s);
enum class Gesture { Pending, Camera, Marker, Continuous, Cancelled };

struct Track {
    uint64_t id = 0;
    Side side = Side::Dead;
    Gesture gesture = Gesture::Pending;
    float u0 = 0, v0 = 0, u = 0, v = 0;   // where it landed (the stick's centre, moved along by a thumb past the edge), now
    uint64_t down_ns = 0;
    float lu = 0, lv = 0;                 // where it landed (kept)
    play::Act act = play::Act::None;      // Grown: the prompt's button
    Side fallback = Side::Dead;           // Grown: the side it would have had without the grown margin
    int own = -1;                         // Own: the control (touch_controls::Id)
    bool plain = false;                   // World, Full: Pending without the pointer (landed on the cross, or no answer in time)
    bool a_tap = false, target = false;   // World, Full: landed on the cross or a creature (a tap is A); Pending: the aim answered `cell`
    bool aimed = false;                   // World, Full, Pending: its ray is set (kept until it is a marker or the camera)
    int cell[3] = {};
    float su = 0, sv = 0;                 // Marker: where it last stood still since still_ns
    uint64_t still_ns = 0, seen_ns = 0;   // Marker: since then; the last frame the aim had its cell in reach
};

// What the world fingers press this frame.
struct Out {
    float lx = 0, ly = 0, tx = 0, ty = 0;
    uint64_t held = 0;
    bool dragging = false, aiming = false;
    bool stick = false;          // the stick finger is down: its centre and point (touch_controls::set_stick)
    float stick_uv[4] = {};
};

void install(play::GameHost* host);   // the host the taps pulse through (null at remove)
float mm(float v);                    // mm in picture heights at the last draw (touch_controls::mm_per_height)
// Game thread, every game-frame tick of a touch mode: the render view the finger rays go through, and in Full the characters near the
// player (core/pkp_resident_census.h) with the player's own position.
void capture(uint64_t base, bool full);
// Any thread: the captured view's eye to look-at distance in world units (the follow camera's distance), 0 with no view.
float view_distance();
// The ray at u, v passes through a creature's body before the aim's cell (null: no cell); at: its position.
bool creature_in_way(float u, float v, const int* cell, float at[3]);
// The world finger in Full; pu, pv: its point at the previous frame (the camera turns by the finger's speed).
void world_finger(Track& t, const play::Finger& f, float pu, float pv, float dt, uint64_t now, Out& o);
// Every frame: a lifted tap waiting for the aim is decided once the aim answers or its wait passed (not live: it presses nothing).
// tracks: the fingers down (a newer world finger's ray is not cleared by the late decision).
void settle_lifted(bool live, uint64_t now, Out& o, const Track* tracks, size_t count);
void drop_lifted();                   // a lifted tap waiting for the aim presses nothing
void clear_aim();                     // the finger's aim pointer cleared (when set)
// The aim's pointer on the finger's ray (aim::set_pointer), kept a little past the last frame that sets it; false with no view.
bool aim_at(const Track& t, uint64_t now, Out& o);
void aim_frame(bool aiming, uint64_t now);   // the frame's end: kept while a finger aims, cleared once its keep ran out
// The interaction cross: remember_cross every frame of mode 2 (its rectangle while in the picture); on_bubble: a finger landing on it (the one
// in the picture now, or last seen within its keep), seen_ms: since it was last seen.
void remember_cross(uint64_t now);
bool on_bubble(const play::Finger& f, uint64_t now);
double cross_seen_ms(uint64_t now);
void reset();                         // feature removed: the aim, the cross and a waiting tap dropped
#if NXRT_TESTTOOLS
void creatures_lines(char* out, size_t size);   // pkp_touch.h creatures_lines
#endif

}  // namespace nxrt::games::pkp::touch_world
