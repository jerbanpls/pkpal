// SPDX-License-Identifier: GPL-3.0-or-later
// Touch input, photo mode's gestures (pkp_touch_photo.h). The pinch reads the spread's speed, not its size: the game zooms while ZR /
// ZL is held (a probe run 2026-11-27: ZL / ZR zoom out / in), so a spread that keeps moving keeps zooming and one that stops stops it.
#include "input/pkp_touch_photo.h"
#include "ui/pkp_touch_map.h"

#include <algorithm>
#include <cmath>

#include "nxrt/log.h"

namespace nxrt::games::pkp::touch_photo {
namespace {

using play::Act;

constexpr const char* kTag = "touch";
constexpr float kSlop = touch_map::kTapSlop;   // picture heights: a finger that moved less has not moved (a tap)
constexpr float kPinchOn = 0.25f;              // spread speed (picture heights per second) that holds ZR / ZL
constexpr float kPinchOff = 0.10f;             // below it the zoom button is let go (hysteresis)
constexpr float kRateTau = 0.048f;             // the spread speed's smoothing time constant, s (half way in one frame at 30 fps)

struct Track { uint64_t id = 0; float u0 = 0, v0 = 0, u = 0, v = 0; bool moved = false; };

struct State {
    Track f[2];
    int n = 0;
    bool pinched = false;     // two fingers were down in this gesture: no look until every finger lifted
    float spread = -1.f;      // the last spread, picture heights (-1: none yet)
    float rate = 0.f;         // its smoothed speed
    int zoom = 0;             // +1 ZR held, -1 ZL held
    bool looking = false;     // a look started in this gesture (the log)
};
State g;

void set_zoom(int z, const char* why) {
    if (z == g.zoom) return;
    g.zoom = z;
    NXLOG_D(kTag, "photo touch: %s -> %s", why, z > 0 ? "ZR" : z < 0 ? "ZL" : "let go");
}

}  // namespace

void frame(const play::Finger* f, size_t n, float dt, Out* o) {
    *o = {};
    const auto down = [&](uint64_t id) {
        return std::any_of(f, f + n, [id](const play::Finger& x) { return x.id == id && x.down && !x.canceled; });
    };
    for (int i = 0; i < g.n;)   // the ones that lifted or are no longer handed over
        if (!down(g.f[i].id)) g.f[i] = g.f[--g.n];
        else ++i;
    float aspect = 16.f / 9.f;
    for (size_t i = 0; i < n; ++i) {
        if (!f[i].down || f[i].canceled) continue;
        aspect = f[i].aspect;
        Track* k = std::find_if(g.f, g.f + g.n, [&](const Track& x) { return x.id == f[i].id; });
        if (k == g.f + g.n) {
            if (g.n == 2) continue;   // a third finger: ignored
            *k = {f[i].id, f[i].down_u, f[i].down_v, f[i].down_u, f[i].down_v, false};
            ++g.n;
        }
        const float pu = k->u, pv = k->v;
        k->u = f[i].u;
        k->v = f[i].v;
        if (!k->moved && std::hypot((k->u - k->u0) * f[i].aspect, k->v - k->v0) > kSlop) k->moved = true;
        if (g.n == 1 && !g.pinched && k->moved && dt > 0.f) {
            if (!g.looking) NXLOG_D(kTag, "photo touch: look (finger %llu)", static_cast<unsigned long long>(k->id));
            g.looking = true;
            o->looking = true;
            o->vx = (k->u - pu) * f[i].aspect / dt;
            o->vy = (k->v - pv) / dt;
        }
    }
    if (g.n == 0) {
        g.pinched = false;
        g.looking = false;
        g.spread = -1.f;
        g.rate = 0.f;
        set_zoom(0, "pinch ended");
        return;
    }
    if (g.n < 2) {
        g.spread = -1.f;
        g.rate = 0.f;
        set_zoom(0, "pinch ended");
        if (g.pinched) o->looking = false;
        return;
    }
    o->looking = false;
    g.pinched = true;
    const float spread = std::hypot((g.f[0].u - g.f[1].u) * aspect, g.f[0].v - g.f[1].v);
    if (g.spread >= 0.f && dt > 0.f) g.rate += ((spread - g.spread) / dt - g.rate) * (1.f - std::exp(-dt / kRateTau));
    g.spread = spread;
    if (g.rate > kPinchOn) set_zoom(1, "pinch out");
    else if (g.rate < -kPinchOn) set_zoom(-1, "pinch in");
    else if (std::fabs(g.rate) < kPinchOff) set_zoom(0, "pinch still");
    if (g.zoom > 0) o->held |= 1ull << static_cast<int>(Act::BtnZR);
    if (g.zoom < 0) o->held |= 1ull << static_cast<int>(Act::BtnZL);
}

void reset() {
    g = State{};
}

}  // namespace nxrt::games::pkp::touch_photo
