// SPDX-License-Identifier: GPL-3.0-or-later
// Camera Distance and Building Camera: the outdoor camera farther away, always or while a block or furniture is in hand.
//
// How the game places its follow camera (main 3.0.0, static reading):
//  * 0x7d7a0 (only caller 0x7d770, once a frame and player) puts the eye behind the look-at point at the camera's distance, sweeps a sphere
//    from the look-at to the eye so that no wall is between them (0x82f80), and lets the distance grow back by its own steps. It returns
//    before all that when the follow camera is not the active one (0x7d81c: menus, talks and cutscenes with a camera of their own).
//  * What it aims for: the wanted distance (camera + 0xb4) and the longest one (+ 0xc0), copied to its stack at 0x7d910 and 0x7d91c
//    (sp + 0x90, sp + 0x4c); 0x85120 reads + 0xb4 again and cuts the distance to it. The look-at's height over the player is + 0xe0,
//    read by 0x800ac (call at 0x7da98).
//  * Every writer of + 0xb4 takes the tuning value of the camera's mode (+ 0x11a; table 0x29502c8): modes 0, 1 and 2 are the player's own
//    choice in the game's settings (+ 0x11c). 3 to 5 are set by the game (5: 0x8c30c, whose picture 0x90034 makes by itself).
//    + 0xe0 is only ever the tuning value (0x8ca4c). So the game's own values can be put back at any time.
//  * Indoors (the world's flag, 0x7f0e0) the function throws its distance away for a fixed one.
//
// One mid hook at 0x7d9d4, before any of these are used: the wanted and the longest distance are multiplied, the look-at is raised. The walls,
// the easing and the angles stay the game's work, and because the follow camera itself moves, Camera aim (pkp_aim.cpp), which casts its ray
// from this camera's eye through its look-at, still aims at the middle of the picture.
// A block or furniture in hand is the player's state 2 (layout::kPressState): taking one out sets it (0x327404, which also empties the hand
// that holds food and materials, + 0x6927), "Put Away" ends it (0x32e5d0: 2 -> 0). The selected slot alone says nothing: it
// stays selected after "Put Away".
#include "mods/pkp_camera.h"
#include "core/pkp_guest.h"
#include "core/pkp_layout.h"
#include "core/pkp_settings.h"

#include <algorithm>

#include "nxrt/log.h"

namespace nxrt::games::pkp {
namespace {

constexpr const char* kTag = "pkp";
constexpr uint64_t kPlacement = M(0x7d9d4);          // mid: x19 = player index, x20 = player, x23 = world, x26 = camera, s8 = seconds
constexpr uint64_t kSpWanted = 0x90, kSpLongest = 0x4c;   // the function's copies of the two distances
constexpr uint64_t kCamWanted = 0xb4, kCamHeight = 0xe0, kCamMode = 0x11a;
constexpr uint64_t kTuningRoot = M(0x3852568);       // [[this] + 0x40]: the camera tuning, whole numbers
constexpr uint64_t kTuningHeight = 0x120, kTuningRadius = 0x6a8;
constexpr uint64_t kTuningWanted[] = {0xd4, 0xd0, 0xd8};   // by mode 0..2 (0x29502c8)

constexpr float kBuildBack = 0.35f, kBuildUp = 60.f;   // Building Camera: this much farther, and this much higher (a block is 100)
constexpr float kPerSecond = 2.f;                      // a change of the picture takes about half a second

struct State {
    uint64_t base = 0;
    float distance = 1.f, back = 0.f, up = 0.f;   // now in force, eased
    bool changed = false;                         // the camera holds values of ours
    int said = -1;
    int logs = 0;
};
State g;

float toward(float v, float target, float step) { return v < target ? std::min(v + step, target) : std::max(v - step, target); }

int hook_placement(::Ctx* c, uint64_t, void*) {
    if (c->x[19]) return 0;   // a second player on this device
    const int percent = settings::live_int(settings::Key::CameraDistance);
    const bool build = settings::live_bool(settings::Key::BuildingCamera);
    const bool wanted = (percent > 100 || build);
    if (!wanted && !g.changed) return 0;

    const uint64_t cam = c->x[26], player = c->x[20], sp = c->x[31];
    const uint64_t root = guest::deref(g.base + kTuningRoot), tuning = root ? guest::deref(root + 0x40) : 0;
    if (!tuning) return 0;
    const auto tuned = [tuning](uint64_t at) { return static_cast<float>(guest::rd<int32_t>(tuning + at)); };
    const uint8_t mode = guest::rd<uint8_t>(cam + kCamMode);
    const float height = tuned(kTuningHeight);
    const bool on = wanted && mode < 3 && !guest::rd<uint8_t>(c->x[23] + layout::kWorldIndoorFlagOff) &&
                    !(guest::call(c, g.base + layout::kIsOnline, 0) & 1);
    const bool building = on && build && guest::rd<uint32_t>(player + layout::kPressState) == layout::kPressStatePlacing;
    bool raise = building;
    if (building) {   // not into a low ceiling
        const uint64_t p = player + layout::kPosition;
        const float sphere[8] = {guest::rd<float>(p), guest::rd<float>(p + 4) + height + kBuildUp, guest::rd<float>(p + 8), 1.f, tuned(kTuningRadius)};
        raise = !(guest::call(c, g.base + layout::kSphereTest, reinterpret_cast<uint64_t>(sphere), layout::kSphereSolid) & 1);
    }

    const float dt = c->v[8].f[0], step = kPerSecond * (dt > 0.f ? std::min(dt, 0.1f) : 0.f);
    g.distance = toward(g.distance, on ? static_cast<float>(percent) / 100.f : 1.f, step);
    g.back = toward(g.back, building ? kBuildBack : 0.f, step * kBuildBack);
    g.up = toward(g.up, raise ? kBuildUp : 0.f, step * kBuildUp);

    const float scale = g.distance * (1.f + g.back);
    if (mode < 3) {
        const float distance = tuned(kTuningWanted[mode]) * scale;
        guest::wr<float>(cam + kCamWanted, distance);
        guest::wr<float>(sp + kSpWanted, distance);
    }
    guest::wr<float>(sp + kSpLongest, guest::rd<float>(sp + kSpLongest) * scale);
    guest::wr<float>(cam + kCamHeight, height + g.up);
    g.changed = scale != 1.f || g.up != 0.f || mode > 2;   // the wanted distance is only put back in the player's modes

    if (const int now = on ? percent * 4 + building * 2 + raise : 0; now != g.said && g.logs < 24) {
        g.said = now;
        ++g.logs;
        NXLOG_I(kTag, "camera: distance %d%%, building %s%s, mode %u, the game's own %ld", on ? percent : 100, building ? "yes" : "no",
                building && !raise ? " (low ceiling)" : "", mode, mode < 3 ? static_cast<long>(tuned(kTuningWanted[mode])) : 0L);
    }
    return 0;
}

void install(const FeatureInstall& in) {
    g.base = in.base;
    in.hooks.add_mid(in.base + kPlacement, &hook_placement);
}

}  // namespace

const Feature kCameraFeature = {.name = "camera", .install = &install};

}  // namespace nxrt::games::pkp
