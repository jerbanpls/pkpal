// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKP2NX contributors
//
// Auto-Run (Key::AutoRun): press the left stick in shortly, and the player keeps going forward as if the stick was held up.
// It starts as the button is let go: held for longer, the press is Hide Screen Info's (pkp_hide_info.cpp).
//
// The game (main 3.0.0) moves the player from the stick in one place, 0x789a94, a virtual of the player's own controller (x19):
//  * It first asks the game's own input lock (0x78abf4: screens, talks, events, loading). Locked, it leaves with no direction and the
//    stick is not read at all.
//  * Then it reads the pad's left stick, x at 0x789cbc and y at 0x789ce8: 0..255, up is 0. A stick at rest is exactly 127, 127 (the
//    dead zone at 0x126c62c). At 0x789cf0 w0 is y, not used yet, and s9 is x - 127.
//  * The camera's turn is added after that (0x789d3c to 0xae746c). So a y put in here runs away from the camera, as the stick does.
// The hook runs in no other place, so "it did not run for a while" is "the player is not in control".
#include "mods/pkp_auto_run.h"

#include "core/pkp_frame_time.h"
#include "core/pkp_guest.h"
#include "core/pkp_layout.h"
#include "core/pkp_settings.h"
#include "nxrt/input_source.h"
#include "nxrt/log.h"

namespace nxrt::games::pkp {
namespace {

constexpr const char* kTag = "pkp";
constexpr uint64_t kStickRead = M(0x789cf0);   // ucvtf s0, w0
constexpr uint64_t kPad = 0xf5;                // controller: u8 pad, 0 the first player
constexpr uint64_t kRest = 127, kUp = 0;
// The player's input component (0x340000 to 0x352000) reads no action of this button; the photo camera (0x94510)
// does, and the player walks there too: no start in photo mode.
constexpr uint64_t kStickClick = 1ull << 4;
constexpr uint64_t kPhotoCamera = M(0x3396e60);   // its table of functions, as 0x93e50 stores it
// What starts a talk, a tool, a screen or a menu: A, X, Y, L, ZL, ZR, Plus, Minus. Not B and R: run and jump, either way round.
constexpr uint64_t kOther = 1ull << 0 | 1ull << 2 | 1ull << 3 | 1ull << 6 | 1ull << 8 | 1ull << 9 | 1ull << 10 | 1ull << 11;
constexpr float kShortPress = 0.5f;            // seconds; Hide Screen Info answers at 1
constexpr uint32_t kLostFrames = 10;           // the game may skip its movement for a frame or two

struct State {
    uint64_t base = 0, buttons = 0;
    uint32_t since_read = kLostFrames;         // frames since the game last read the stick for the player
    FrameTime time;
    float held = 0;                            // seconds the stick is held in; from kShortPress on this press does nothing more
    bool on = false;
    bool rested = false;                       // the stick was let go since the start: from then on moving it ends the run
} g;

void stop(const char* why) {
    g.on = false;
    NXLOG_I(kTag, "auto-run: off: %s", why);
}

int hook_stick(::Ctx* c, uint64_t, void*) {
    if (guest::rd<uint8_t>(c->x[19] + kPad) != 0) return 0;
    g.since_read = 0;
    if (!g.on) return 0;
    if (static_cast<uint32_t>(c->x[0]) == kRest && c->v[9].f[0] == 0.0f) {
        g.rested = true;
        c->x[0] = kUp;
    } else if (g.rested) {
        stop("the stick was moved");
    }
    return 0;
}

bool in_photo_mode() {
    const uint64_t manager = guest::deref(g.base + layout::kCameraManager);
    int8_t active = -1;
    return manager && guest::read(manager + layout::kActiveCamera, active) && active >= 0 &&
           guest::deref(guest::deref(manager + layout::kCameras + static_cast<uint64_t>(active) * 8)) == g.base + kPhotoCamera;
}

void frame(::Ctx* c) {
    const uint64_t buttons = hid::sampled_buttons(), pressed = buttons & ~g.buttons;
    g.buttons = buttons;
    const bool let_go = !(buttons & kStickClick) && g.held > 0 && g.held < kShortPress;
    const float passed = g.time.step();
    g.held = buttons & kStickClick ? g.held + passed : 0;
    if (g.since_read < kLostFrames) ++g.since_read;
    const bool control = g.since_read < kLostFrames;
    if (g.on) {
        if (!control) stop("the player is not in control");
        else if (pressed & (kStickClick | kOther)) stop("a button was pressed"), g.held = kShortPress;
        return;
    }
    if (!let_go || !control || !settings::live_bool(settings::Key::AutoRun) ||
        (guest::call(c, g.base + layout::kIsOnline, 0) & 1) || in_photo_mode())
        return;
    g.on = true;
    g.rested = false;
    NXLOG_I(kTag, "auto-run: on");
}

// Only on game 3.0.0, as Faster walking: the place was not looked up in 2.0.1a.
void install(const FeatureInstall& in) {
    g.base = in.base;
    if (!in.hooks.add_mid(in.base + kStickRead, &hook_stick)) NXLOG_W(kTag, "auto-run: off, the stick hook was refused");
}

}  // namespace

const Feature kAutoRunFeature = {.name = "auto_run", .install = &install, .game_frame = &frame};

}  // namespace nxrt::games::pkp
