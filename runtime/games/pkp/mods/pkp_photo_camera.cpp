// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKP2NX contributors
// Free Photo Camera (Key::PhotoCamera): in photo mode, L + R lets the camera go. The left stick then moves it, L lowers it
// and R raises it; L + R again, or leaving photo mode, puts it back.
//
// How the game's photo camera works (main 3.0.0, static reading):
//  * One object per player (vtable 0x3396e60). 0x94040 updates it once a frame (called at 0xc25d8 for the active camera only, s0 =
//    seconds): state + 0xf4 is 1 while it opens, 2 in use, 3 to 6 while it changes side, kind or height, 7 and 8 while it closes.
//  * 0x96370 then places it: by its kind (+ 0x94: 0 through the player's eyes, 1 selfie, 2 left standing, 3 through another's) the eye
//    (+ 0x50) and the look-at (+ 0x60) are made anew from the player's place and copied to the player's view (0x49c0, 0x49d0).
//    From 0x96490 on that eye decides whether the player is close enough to be left undrawn, and what else near it is.
//    In state 4 the kind is changing behind a fade: nothing is made anew.
//  * The selfie's wall test (0x97ac0) moves eye and look-at along the line between them, so the direction stays the player's.
//
// So one place after that, 0x96498, puts another eye in, with the game's own direction, zoom and tilt. Nothing of it is kept by the
// game: without the mod's write the next frame is the game's own again. The picture, and what a photo challenge finds in it, are made
// from that view by the game. The player walks with the left stick in photo mode too (the exception for screen 0xa2 in 0x78abf4), so the
// stick is at rest for the player (0x789cf0, as pkp_auto_run.cpp) while it moves the camera.
#include "mods/pkp_photo_camera.h"

#include <cmath>

#include "core/pkp_guest.h"
#include "core/pkp_layout.h"
#include "core/pkp_settings.h"
#include "nxrt/input_source.h"
#include "nxrt/log.h"

namespace nxrt::games::pkp {
namespace {

constexpr const char* kTag = "pkp";
constexpr uint64_t kUpdate = M(0x94040);        // entry: x0 = photo camera, s0 = seconds
constexpr uint64_t kPlaced = M(0x96498);        // mid: x19 = photo camera
constexpr uint64_t kStickRead = M(0x789cf0);    // mid: x19 = the player's controller, w0 = y, s9 and [sp + 0x10] = x - 127
constexpr uint64_t kPlayer = 8, kEye = 0x50, kLookAt = 0x60, kTilt = 0x88, kKind = 0x94, kTiltSpeed = 0xf0, kState = 0xf4;
constexpr uint64_t kBusy = 0xfb;                // u16: u8 a picture or a change, u8 a list of the photo screen is open
constexpr uint64_t kViews = M(0x36e3c98), kViewEye = 0x49c0;   // [this]: the first player's view: eye, look-at
constexpr uint64_t kStickX = 0x2d0, kStickY = 0x2d4;   // input manager: the first pad's left stick, -1 to 1, down is positive (0x126bd7c)
constexpr uint64_t kPad = 0xf5;                 // controller: u8 pad
constexpr float kDead = 0.25f;                  // the photo camera's own dead zone (0x94ce8)
constexpr uint64_t kL = 1ull << 6, kR = 1ull << 7, kZLZR = 1ull << 8 | 1ull << 9;

constexpr float kSpeed = 1000.f, kUpSpeed = 600.f;   // a second; a block is 100
constexpr float kRadius = 25.f;                      // kept between the camera and solid things
constexpr float kWorldEdge = 102400.f, kWorldHeight = 12800.f, kColumn = 3200.f;   // 0x87660..0x876e8

struct Vec { float v[3]; };

struct State {
    uint64_t base = 0;
    uint64_t cam = 0;    // the photo camera that was let go, 0: none
    bool both = false;   // L + R held
    Vec eye{};
    float tilt = 0.f;    // before L or R tilted it
} g;

// Inside the town's own columns: the game's own look into the chunk map (0x8767c..0x876e8).
bool in_world(const Vec& p) {
    const uint64_t world = guest::deref(g.base + layout::kWorld), map = world ? guest::deref(world + layout::kWorldChunkMap) : 0;
    const float x = p.v[0] + kWorldEdge, z = p.v[2] + kWorldEdge;
    if (!map || !(x >= 0.f && x < 2 * kWorldEdge && z >= 0.f && z < 2 * kWorldEdge && p.v[1] >= 0.f && p.v[1] < kWorldHeight)) return false;
    const auto column = static_cast<uint32_t>(x / kColumn) + static_cast<uint32_t>(z / kColumn) * 64;
    return guest::rd<uint16_t>(map + column * 2) < layout::kChunkSlots;
}

bool touches(::Ctx* c, const Vec& p) {
    const float sphere[8] = {p.v[0], p.v[1], p.v[2], 1.f, kRadius};
    return guest::call(c, g.base + layout::kSphereTest, reinterpret_cast<uint64_t>(sphere), layout::kSphereSolid) & 1;
}

// One axis after the other, so the camera slides along a wall. From a place that touches something it can get out.
void move(::Ctx* c, uint64_t cam, uint64_t buttons, float dt) {
    const uint64_t input = guest::deref(g.base + layout::kInputMgr);
    float x = input ? guest::rd<float>(input + kStickX) : 0.f, y = input ? guest::rd<float>(input + kStickY) : 0.f;
    if (std::fabs(x) <= kDead) x = 0.f;
    if (std::fabs(y) <= kDead) y = 0.f;
    float ahead_x = guest::rd<float>(cam + kLookAt) - guest::rd<float>(cam + kEye);
    float ahead_z = guest::rd<float>(cam + kLookAt + 8) - guest::rd<float>(cam + kEye + 8);
    const float length = std::sqrt(ahead_x * ahead_x + ahead_z * ahead_z);
    if (!(length > 0.001f)) return;   // straight up or down
    const float step = kSpeed * dt / length;
    const float by[3] = {(-ahead_x * y - ahead_z * x) * step, (buttons & kR ? kUpSpeed : buttons & kL ? -kUpSpeed : 0.f) * dt,
                         (-ahead_z * y + ahead_x * x) * step};
    for (int i = 0; i < 3; ++i) {
        Vec next = g.eye;
        next.v[i] += by[i];
        if (by[i] != 0.f && in_world(next) && (!touches(c, next) || touches(c, g.eye))) g.eye = next;
    }
}

int hook_update(::Ctx* c, uint64_t, void*) {
    const uint64_t cam = c->x[0];
    if (guest::rd<uint8_t>(cam + kPlayer)) return 0;   // a second player on this device
    const uint32_t state = guest::rd<uint32_t>(cam + kState);
    const bool on = settings::live_bool(settings::Key::PhotoCamera) && state >= 2 && state <= 6 &&
                    guest::rd<uint8_t>(cam + kKind) < 2 && !(guest::call(c, g.base + layout::kIsOnline, 0) & 1);
    const uint64_t buttons = on ? hid::sampled_buttons() : 0;
    const bool both = (buttons & kL) && (buttons & kR) && !(buttons & kZLZR), pressed = both && !g.both;
    g.both = both;
    const bool ready = state == 2 && !guest::rd<uint16_t>(cam + kBusy);
    if (g.cam && (!on || pressed)) {
        g.cam = 0;
        NXLOG_I(kTag, "photo camera: back to the game's own (%s)", on ? "L + R" : "photo mode or its kind ended");
    } else if (pressed && ready) {
        g.cam = cam;
        g.eye = guest::rd<Vec>(cam + kEye);
        NXLOG_I(kTag, "photo camera: free, from %d, %d, %d", static_cast<int>(g.eye.v[0]), static_cast<int>(g.eye.v[1]), static_cast<int>(g.eye.v[2]));
    }
    if (!on) return 0;
    if (g.cam || both) {   // L and R do not tilt now: a tilt goes on only while it has a speed
        guest::wr<float>(cam + kTilt, g.tilt);
        guest::wr<float>(cam + kTiltSpeed, 0.f);
    } else if (!(buttons & (kL | kR))) {
        g.tilt = guest::rd<float>(cam + kTilt);
    }
    const float dt = c->v[0].f[0];
    if (g.cam && ready && !both && dt > 0.f) move(c, cam, buttons, dt < 0.1f ? dt : 0.1f);
    return 0;
}

int hook_placed(::Ctx* c, uint64_t, void*) {
    const uint64_t cam = c->x[19];
    if (cam != g.cam || guest::rd<uint32_t>(cam + kState) == 4) return 0;
    const Vec eye = guest::rd<Vec>(cam + kEye);
    Vec at = guest::rd<Vec>(cam + kLookAt);
    for (int i = 0; i < 3; ++i) at.v[i] += g.eye.v[i] - eye.v[i];
    const uint64_t view = guest::rd<uint64_t>(g.base + kViews) + kViewEye;
    guest::wr(cam + kEye, g.eye), guest::wr(view, g.eye);
    guest::wr(cam + kLookAt, at), guest::wr(view + 0x10, at);
    return 0;
}

int hook_stick(::Ctx* c, uint64_t, void*) {
    if (!g.cam || guest::rd<uint8_t>(c->x[19] + kPad)) return 0;
    const uint64_t manager = guest::rd<uint64_t>(g.base + layout::kCameraManager);
    if (guest::rd<uint64_t>(manager + layout::kCameras + guest::rd<uint8_t>(manager + layout::kActiveCamera) * 8) != g.cam) {
        g.cam = 0;   // photo mode was cut off
        return 0;
    }
    c->x[0] = 127;
    c->v[9].f[0] = 0.f;
    guest::wr<float>(c->x[31] + 0x10, 0.f);   // stored at 0x789ce4 already, read again at 0x789d40
    return 0;
}

void install(const FeatureInstall& in) {
    g.base = in.base;
    if (!in.hooks.add_mid(in.base + kStickRead, &hook_stick) || !in.hooks.add_mid(in.base + kPlaced, &hook_placed) ||
        !in.hooks.add_entry(in.base + kUpdate, &hook_update))
        NXLOG_W(kTag, "photo camera: off, a hook was refused");
}

}  // namespace

const Feature kPhotoCameraFeature = {.name = "photo_camera", .install = &install};

}  // namespace nxrt::games::pkp
