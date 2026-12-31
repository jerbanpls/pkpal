// SPDX-License-Identifier: GPL-3.0-or-later
// Touch input, the stick and the camera (pkp_touch_move.h). Distances in mm through touch_controls::mm_per_height.
//   stick   (touch mode Full) a finger landing in the left kStickZoneU of the picture's width and below kStickTop of its height (the bottom left area), when
//           none is the stick yet: the left stick (travel kStickRadiusMm), centred where it landed and staying there (a push past its
//           edge is a full push); pushed to the edge it also holds Run (the game's button for Run, not a fixed B), never as a tap: that button's tap
//           puts a held item away (run_frame). Drawn while the own controls are (touch_controls::set_stick). When its ray meets a
//           creature's body (a resident standing left takes taps) a tap there is A
//           (effective(6), not when A is on a prompt), decided at the lift: a resident following the player sits bottom left, a world
//           finger there would leave no way to walk
//   camera  a world finger that moved past the slop: the right stick by the finger's speed. In touch mode Surfaces the pad plays the
//           world: no stick, a world finger that moved past the slop is the camera and nothing else (a tap presses nothing, logged
//           "-> nothing (mode 1)"; a hold starts nothing).
// The camera's speed and inverts are [pkp] touch_camera_speed / _invert_x / _invert_y in both touch modes, read again when the
// settings' generation moved. Logs: "world touch: stick zone: ...", "world touch: camera speed ..." (the camera keys, read at the first
// touch frame and at every settings change).
#include "input/pkp_touch_move.h"
#include "core/pkp_settings.h"
#include "input/pkp_touch_controls.h"
#include "nxrt/input.h"
#include "ui/pkp_touch_map.h"

#include <algorithm>
#include <cmath>

#include "nxrt/log.h"

namespace nxrt::games::pkp::touch_move {
namespace {

using play::Act;
using touch_world::kMs;
using touch_world::mm;

constexpr const char* kTag = "touch";
// Mode 2's run (run_frame): the run button's tap puts a held item away (also undoes a transformation, calls the water ride), and a
// thumb resting at the edge wobbles under kRunAt. So the button is pressed only after kRunOnNs at or above kRunAt, let go only after
// kRunOffNs under kRunOffAt (or with the stick lifted), and once pressed held at least kRunMinNs: never a tap.
constexpr float kRunOffAt = 0.6f;
constexpr uint64_t kRunOnNs = 150 * kMs, kRunOffNs = 500 * kMs, kRunMinNs = 800 * kMs;
constexpr float kSlop = touch_map::kTapSlop;   // Surfaces: a finger that moved less than this has not moved
constexpr uint64_t kTapNs = touch_map::kTapNs;   // Surfaces: a tap's longest contact
constexpr uint64_t kMinTapNs = touch_map::kMinTapNs;
constexpr float kTurnPerHeight = 1.0f;       // direct camera: radians for a finger travelling one picture height at touch_camera_speed 100 (the default 200 turns 2 rad: a third of the width, 0.8 heights on a phone, is about 90 degrees)
constexpr float kCamFull = 1.2f;             // finger speed (heights per second) of a full right stick at touch_camera_speed 100
constexpr float kCamSmooth = 0.5f, kCamDead = 0.02f, kPadDead = 0.12f;
constexpr float kPhotoDead = 0.26f;          // the photo camera ignores |stick| <= 0.25 (input/pkp_stick_cameras.cpp): a slow drag still turns
constexpr uint16_t kRunAction = 55;           // the game action Run (touch_controls::effective gives its button: B, or what a setting swapped)
namespace full1 {   // Full outside mode 2: upstream's values
constexpr float kStickZone = 0.38f;          // of the picture's width: a finger landing left of it is the stick
constexpr float kStickMargin = 0.46f;        // of the width: in the margin beside the zone too; a tap there presses nothing, logged
constexpr float kStickRadius = 0.11f;        // full deflection, of the height
constexpr uint64_t kHoldNs = 230 * kMs;      // a world finger held still this long holds ZR
}  // namespace full1

struct State {
    play::GameHost* host = nullptr;
    float cam_x = 0, cam_y = 0;
    uint32_t cam_gen = ~0u;                // settings::generation() the camera keys below were read at
    float cam_speed = 0.f, cam_sx = 1.f, cam_sy = 1.f;   // touch_camera_speed / 100 (0 until the first frame reads the keys); -1 for an inverted axis
    float run_len = 0.f;                   // mode 2: the stick's deflection this frame (0: no stick finger), read and zeroed by run_frame
    bool run_on = false, run_logged = false;
    uint64_t run_since = 0, run_pressed = 0;   // the deflection crossed its threshold (0: not crossed); the button went down
    Act run_act = Act::None;               // the button pressed (kept until let go: a setting swap meanwhile lets go the same one)
};
State g;

// The floating stick, both stick paths: the centre follows a thumb that runs past the edge (radius), the left stick past the dead
// zone, run held from kRunAt.
// run Act::None: no button (mode 2's run_frame decides it).
// follow: the centre moves along when the finger goes past the radius (Surfaces/upstream); false: the stick stays where the finger landed and
// the deflection stays full beyond the radius (mode 2).
void deflect(touch_world::Track& t, const play::Finger& f, float radius, Act run, touch_world::Out& o, bool follow = true) {
    const float dx = (t.u - t.u0) * f.aspect, dy = t.v - t.v0, dist = std::hypot(dx, dy);
    if (follow && dist > radius) {
        const float k = (dist - radius) / dist;
        t.u0 += dx * k / f.aspect;
        t.v0 += dy * k;
    }
    const float len = std::min(1.f, dist / radius);
    if (len <= kStickDead || dist <= 0) return;
    o.lx = dx / dist * len;
    o.ly = -dy / dist * len;
    if (run != Act::None && len >= kRunAt) o.held |= 1ull << static_cast<int>(run);
}

}  // namespace

void install(play::GameHost* host) { g.host = host; }

void camera_keys() {
    if (const uint32_t gen = settings::generation(); gen != g.cam_gen) {
        g.cam_gen = gen;
        g.cam_speed = static_cast<float>(settings::get_int(settings::Key::TouchCameraSpeed)) / 100.f;
        g.cam_sx = settings::get_bool(settings::Key::TouchCameraInvertX) ? -1.f : 1.f;
        g.cam_sy = settings::get_bool(settings::Key::TouchCameraInvertY) ? -1.f : 1.f;
        NXLOG_I(kTag, "world touch: camera speed %.0f%%, invert x %d y %d", g.cam_speed * 100.f, g.cam_sx < 0 ? 1 : 0, g.cam_sy < 0 ? 1 : 0);
    }
}

bool stick_landing(const play::Finger& f, touch_world::Track* t) {
    if (f.u >= kStickZoneU || f.v <= kStickTop) return false;
    float at[3];
    if (touch_world::creature_in_way(f.u, f.v, nullptr, at)) {
        t->a_tap = true;
        NXLOG_D(kTag, "world touch: stick zone: a creature under the finger (at %.0f,%.0f,%.0f): a tap is A", at[0], at[1], at[2]);
    }
    return true;
}

void stick_finger(touch_world::Track& t, const play::Finger& f, touch_world::Out& o) {
    if (!f.down) {   // landed on a creature (stick_landing) and lifted as a tap: A
        const uint64_t held = f.up_ns - t.down_ns;
        if (!t.a_tap || held > touch_world::kTapFullNs || held < kMinTapNs ||
            std::hypot((t.u - t.lu) * f.aspect, t.v - t.lv) >= mm(touch_world::kSlopMm))
            return;
        if (touch_map::a_on_prompt()) {
            NXLOG_D(kTag, "world touch: tap at %.3f,%.3f on a creature in the stick zone -> nothing (A is on a prompt)", t.lu, t.lv);
            return;
        }
        const Act a = touch_controls::effective(6);
        g.host->pulse(a);
        NXLOG_D(kTag, "world touch: tap at %.3f,%.3f on a creature in the stick zone (down %.0f ms) -> %s", t.lu, t.lv,
                static_cast<double>(held) / kMs, a == Act::BtnA ? "A" : play::act_info(a).name);
        return;
    }
    deflect(t, f, mm(kStickRadiusMm), Act::None, o, false);
    g.run_len = std::hypot(o.lx, o.ly);
    o.stick = true;   // drawn where deflect left the centre
    o.stick_uv[0] = t.u0, o.stick_uv[1] = t.v0, o.stick_uv[2] = t.u, o.stick_uv[3] = t.v;
}

void run_frame(bool m2, bool live, uint64_t now, touch_world::Out& o) {
    const float len = g.run_len;
    g.run_len = 0.f;
    if (!m2) {   // the button already went with the swap's release (or never was down outside mode 2)
        g.run_on = false;
        g.run_since = 0;
        return;
    }
    if (!g.run_logged) {
        g.run_logged = true;
        NXLOG_I(kTag, "world touch: run on at %.2f for %llu ms, off under %.2f for %llu ms, held at least %llu ms", kRunAt,
                static_cast<unsigned long long>(kRunOnNs / kMs), kRunOffAt, static_cast<unsigned long long>(kRunOffNs / kMs),
                static_cast<unsigned long long>(kRunMinNs / kMs));
    }
    if (!live) {   // a screen or a load: let go at once, as every other held control (no world input is read: no tap)
        if (g.run_on)
            NXLOG_I(kTag, "world touch: run let go (%s, held %llu ms): a screen opened or the player is not loaded",
                    play::act_info(g.run_act).name, static_cast<unsigned long long>((now - g.run_pressed) / kMs));
        g.run_on = false;
        g.run_since = 0;
        return;
    }
    if (!touch_controls::sprint_enabled()) {   // the Sprint button is off: the stick's edge is only a full push
        if (g.run_on) NXLOG_I(kTag, "world touch: run let go (%s, held %llu ms): sprint off", play::act_info(g.run_act).name, static_cast<unsigned long long>((now - g.run_pressed) / kMs));
        g.run_on = false;
        g.run_since = 0;
        return;
    }
    const bool cross = g.run_on ? len < kRunOffAt : len >= kRunAt;
    if (!cross) g.run_since = 0;
    else if (!g.run_since) g.run_since = now;
    if (!g.run_on && g.run_since && now - g.run_since >= kRunOnNs) {
        g.run_on = true;
        g.run_pressed = now;
        g.run_since = 0;
        g.run_act = touch_controls::effective(kRunAction);
        NXLOG_I(kTag, "world touch: run pressed (%s)", play::act_info(g.run_act).name);
    } else if (g.run_on && g.run_since && now - g.run_since >= kRunOffNs && now - g.run_pressed >= kRunMinNs) {
        g.run_on = false;
        g.run_since = 0;
        NXLOG_I(kTag, "world touch: run let go (%s, held %llu ms)", play::act_info(g.run_act).name,
                static_cast<unsigned long long>((now - g.run_pressed) / kMs));
    }
    if (g.run_on) o.held |= 1ull << static_cast<int>(g.run_act);
}

// flip_vertical (mode 2): a drag to the right turns the view right (as a mouse and as the other touch
// modes), a drag up looks down. false (the other touch modes): a drag up looks up, as before. The Invert switches reverse each axis.
void camera_drag(const touch_world::Track& t, const play::Finger& f, float pu, float pv, float dt, touch_world::Out& o, bool flip_vertical) {
    const float sv = flip_vertical ? -1.f : 1.f;
    if (settings::get_bool(settings::Key::MouseCamera) && g.host) {
        // Direct: the finger's travel since the last frame goes to the game's mouse camera as counts (finger = turn, no easing, no
        // sampling of a speed); the mouse camera's own signs and inverts are undone, the touch inverts apply instead.
        const play::MouseSettings& m = g.host->settings().mouse;
        if (m.yaw_rad > 0.0 && m.pitch_rad > 0.0) {
            const double k = static_cast<double>(kTurnPerHeight * g.cam_speed);
            static bool logged = false;   // once per run: which of the two camera paths is in use
            if (!logged) {
                logged = true;
                NXLOG_I(kTag, "world touch: camera drag goes straight to the mouse camera (%.2f rad per picture height); drag right = view right, drag up = look %s (invert x %d, y %d)", static_cast<double>(k), flip_vertical ? "down" : "up", g.cam_sx < 0 ? 1 : 0, g.cam_sy < 0 ? 1 : 0);
            }
            input::mouse_delta_add(static_cast<double>((t.u - pu) * f.aspect) * k / m.yaw_rad * g.cam_sx * (m.invert_x ? -1.0 : 1.0),
                                   static_cast<double>(sv * -(t.v - pv)) * k / m.pitch_rad * g.cam_sy * (m.invert_y ? -1.0 : 1.0));
            return;
        }
    }
    o.dragging = true;   // the mouse camera is off: the right stick by the finger's speed (camera())
    o.tx = (t.u - pu) * f.aspect / dt / kCamFull * g.cam_speed * g.cam_sx;
    o.ty = sv * -(t.v - pv) / dt / kCamFull * g.cam_speed * g.cam_sy;
}

void surfaces_finger(touch_world::Track& t, const play::Finger& f, float pu, float pv, float dt, touch_world::Out& o) {
    using touch_world::Gesture;
    if (t.gesture == Gesture::Pending && std::hypot((t.u - t.u0) * f.aspect, t.v - t.v0) > kSlop) t.gesture = Gesture::Camera;
    if (f.down) {
        if (t.gesture == Gesture::Camera) camera_drag(t, f, pu, pv, dt, o);
    } else if (t.gesture == Gesture::Pending && f.up_ns - t.down_ns <= kTapNs) {
        NXLOG_D(kTag, "world touch: tap at %.3f,%.3f -> nothing (mode 1)", t.lu, t.lv);
    }
}

bool stick_landing_full1(const play::Finger& f) { return f.u < full1::kStickMargin; }

void stick_finger_full1(touch_world::Track& t, const play::Finger& f, touch_world::Out& o) {
    if (!f.down) {
        const bool tap = f.up_ns - t.down_ns <= kTapNs && std::hypot((t.u - t.lu) * f.aspect, t.v - t.lv) <= kSlop;
        if (tap && t.lu >= full1::kStickZone)
            NXLOG_D(kTag, "world touch: tap at %.3f,%.3f -> nothing (beside the stick zone, u < %.2f)", t.lu, t.lv, full1::kStickMargin);
        return;
    }
    deflect(t, f, full1::kStickRadius, Act::BtnB, o);
}

void world_finger_full1(touch_world::Track& t, const play::Finger& f, float pu, float pv, float dt, uint64_t now, touch_world::Out& o) {
    using touch_world::Gesture;
    if (t.gesture == Gesture::Pending && std::hypot((t.u - t.u0) * f.aspect, t.v - t.v0) > kSlop) t.gesture = Gesture::Camera;
    if (t.gesture == Gesture::Pending && f.down && now - t.down_ns >= full1::kHoldNs) {
        t.gesture = Gesture::Continuous;
        NXLOG_D(kTag, "world touch: hold at %.3f,%.3f -> ZR, the move aimed at the finger", t.u, t.v);
    }
    if (f.down) {
        if (t.gesture == Gesture::Continuous) {
            touch_world::aim_at(t, now, o);
            o.held |= 1ull << static_cast<int>(Act::BtnZR);
        } else if (t.gesture == Gesture::Camera) {
            camera_drag(t, f, pu, pv, dt, o);
        }
        return;
    }
    if (t.gesture == Gesture::Continuous) touch_world::aim_at(t, now, o);   // the aim kept from the lift, as upstream (the action's start)
    const uint64_t held = f.up_ns - t.down_ns;
    if (t.gesture != Gesture::Pending || held > kTapNs) return;
    if (held < kMinTapNs) {
        NXLOG_D(kTag, "world touch: tap at %.3f,%.3f -> nothing (down %.1f ms, under %llu ms)", t.u, t.v, static_cast<double>(held) / kMs,
                static_cast<unsigned long long>(kMinTapNs / kMs));
    } else if (t.lu < full1::kStickMargin) {
        NXLOG_D(kTag, "world touch: tap at %.3f,%.3f -> nothing (beside the stick zone, u < %.2f)", t.lu, t.lv, full1::kStickMargin);
    } else {
        const bool prompt = touch_map::a_on_prompt();
        if (!prompt) g.host->pulse(Act::BtnA);
        NXLOG_D(kTag, "world touch: tap at %.3f,%.3f (down %.0f ms) -> %s", t.u, t.v, static_cast<double>(held) / kMs,
                prompt ? "nothing (A is on a prompt, or no current picture)" : "A");
    }
}

void photo_look(float vx, float vy, touch_world::Out& o) {
    o.dragging = true;
    o.tx = vx / kCamFull * g.cam_speed * g.cam_sx;
    o.ty = -vy / kCamFull * g.cam_speed * g.cam_sy;
}

void camera(const touch_world::Out& o, bool photo, float* rx, float* ry) {
    const float lift = photo ? kPhotoDead : kPadDead;
    float tx = o.dragging ? o.tx : 0.f, ty = o.dragging ? o.ty : 0.f;
    if (const float len = std::hypot(tx, ty); len > 1.f) { tx /= len; ty /= len; }
    g.cam_x += (tx - g.cam_x) * kCamSmooth;
    g.cam_y += (ty - g.cam_y) * kCamSmooth;
    *rx = *ry = 0;
    const float r = std::hypot(g.cam_x, g.cam_y);
    if (r < kCamDead) {
        g.cam_x = g.cam_y = 0;
        return;
    }
    const float k = (lift + (1.f - lift) * r) / r;
    *rx = std::clamp(g.cam_x * k, -1.f, 1.f);
    *ry = std::clamp(g.cam_y * k, -1.f, 1.f);
}

void stop_camera() { g.cam_x = g.cam_y = 0; }

void reset() {
    g.cam_x = g.cam_y = 0;
    g.run_len = 0.f;
    g.run_on = false;
    g.run_since = 0;
    g.cam_gen = ~0u;
}

}  // namespace nxrt::games::pkp::touch_move
