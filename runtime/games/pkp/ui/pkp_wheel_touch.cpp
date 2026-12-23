// SPDX-License-Identifier: GPL-3.0-or-later
// Game layer: touch taps and mouse direction on a wheel slot (pkp_wheel_touch.h). The slot's direction is taken from the kept pane
// picture: the wheel's item panes (two per slot, same rectangle: one kept) form a ring of 8 around canvas 960, 504; the stick points
// from the ring's centre to the touched slot's centre. A desk run (vpad switch pad, the emote wheel's first slot): the left stick at 0.8, -0.5
// highlighted the top right slot and A closed the wheel; the stick pushed right and let go kept the right slot
// highlighted; a D-right pulse did the same. Steps: the stick held kStickNs (3 game frames at 20 fps), centred kGapNs, A held kPressNs.
// Logs under "touch": "wheel touch: slot k of n (stick x, y) then A".
#include "ui/pkp_wheel_touch.h"
#include "core/pkp_layout.h"
#include "ui/pkp_menu_picture.h"
#include "ui/pkp_touch_map.h"

#include <algorithm>
#include <chrono>
#include <cmath>

#include "nxrt/log.h"
#include "play_types.h"

namespace nxrt::games::pkp::wheel_touch {
namespace {

constexpr const char* kTag = "touch";
constexpr uint64_t kMs = 1000000;
constexpr uint64_t kStickNs = 150 * kMs, kGapNs = 100 * kMs, kPressNs = 100 * kMs;
constexpr int kMaxSlots = 16;   // the wheels have 8; a picture with more distinct item panes of the layout is not a wheel taken

struct State {
    bool on = false;
    uint64_t t0 = 0;        // the sequence's start (0: the next output)
    uint64_t screen = 0;    // the top screen it started on
    float sx = 0, sy = 0;   // the stick toward the slot
};
State g;

struct MouseState {
    uint64_t screen = 0;
    uint64_t target = 0;
    std::chrono::steady_clock::time_point stick_until{}, confirm_at{};
    bool confirm_pending = false;
    float sx = 0, sy = 0;
};
MouseState mouse;

}  // namespace

bool ring(const std::vector<menu_picture::Pane>& panes, Ring* r) {
    float cx[kMaxSlots], cy[kMaxSlots], w = 0;
    int n = 0;
    for (const auto& p : panes) {
        if (p.lay_id != layout::kLayMoveWheel || !p.item) continue;
        bool dup = false;
        for (int i = 0; i < n; ++i) dup |= std::fabs(cx[i] - p.cx()) < 4.f && std::fabs(cy[i] - p.cy()) < 4.f;
        if (dup) continue;
        if (n == kMaxSlots) return false;
        cx[n] = p.cx(), cy[n] = p.cy(), ++n;
        w = std::max(w, p.x1 - p.x0);
    }
    if (n < 3) return false;
    float mx = 0, my = 0, d = 0;
    for (int i = 0; i < n; ++i) mx += cx[i], my += cy[i];
    mx /= static_cast<float>(n), my /= static_cast<float>(n);   // the ring's centre
    for (int i = 0; i < n; ++i) d += std::hypot(cx[i] - mx, cy[i] - my);
    *r = {mx, my, d / static_cast<float>(n), w, n};
    return true;
}

bool start(uint64_t pane) {
    const auto& panes = menu_picture::picture().panes;
    const menu_picture::Pane* hit = nullptr;
    for (const auto& p : panes)
        if (p.ptr == pane) hit = &p;
    if (!hit || hit->lay_id != layout::kLayMoveWheel || !hit->item) return false;
    Ring r;
    if (!ring(panes, &r)) return false;
    const float mx = r.cx, my = r.cy;
    const int n = r.n;
    const float dx = hit->cx() - mx, dy = my - hit->cy(), len = std::hypot(dx, dy);   // + = right and up
    if (len < 1.f) return false;
    g = {true, 0, touch_map::snapshot().top.screen, dx / len, dy / len};
    const float deg = std::atan2(dx, dy) * 57.29578f;   // clockwise from the top
    NXLOG_D(kTag, "wheel touch: slot %d of %d (stick %.2f, %.2f) then A", (static_cast<int>(std::lround(deg * n / 360.f)) % n + n) % n, n,
            g.sx, g.sy);
    return true;
}

void output(uint64_t now_ns, float* lx, float* ly, uint64_t* held) {
    if (!g.on) return;
    if (touch_map::snapshot().top.screen != g.screen) {   // the wheel closed (A ran, or a B, a door)
        g.on = false;
        return;
    }
    if (!g.t0) g.t0 = now_ns;
    const uint64_t t = now_ns - g.t0;
    if (t < kStickNs) {
        *lx = g.sx;
        *ly = g.sy;
    } else if (t >= kStickNs + kGapNs && t < kStickNs + kGapNs + kPressNs) {
        *held |= 1ull << static_cast<int>(play::Act::BtnA);
    } else if (t >= kStickNs + kGapNs + kPressNs) {
        g.on = false;
    }
}

void stop() { g.on = false; }

void mouse_frame(const std::vector<menu_picture::Pane>& panes, float x, float y, bool pointer_shown, bool click,
                 float* lx, float* ly, play::Act* press) {
    using namespace std::chrono;
    if (!lx || !ly || !press) return;
    const uint64_t screen = touch_map::snapshot().top.screen;
    if (mouse.screen != screen) {
        mouse = {};
        mouse.screen = screen;
    }

    const menu_picture::Pane* hit = nullptr;
    if (pointer_shown) {
        for (const auto& p : panes) {
            if (p.lay_id != layout::kLayMoveWheel || !p.item || !p.contains(x, y)) continue;
            if (!hit || p.area() < hit->area()) hit = &p;
        }
    }
    const uint64_t target = hit ? hit->ptr : 0;
    const auto now = steady_clock::now();
    if (target != mouse.target) {
        mouse.target = target;
        mouse.confirm_pending = false;
        if (hit) {
            Ring r;
            if (ring(panes, &r)) {
                const float dx = hit->cx() - r.cx;
                const float dy = r.cy - hit->cy();
                const float len = std::hypot(dx, dy);
                if (len >= 1.f) {
                    mouse.sx = dx / len;
                    mouse.sy = dy / len;
                    mouse.stick_until = now + nanoseconds(kStickNs);
                    const float deg = std::atan2(dx, dy) * 57.29578f;
                    NXLOG_D(kTag, "wheel mouse: hover slot %d of %d (stick %.2f, %.2f)",
                            (static_cast<int>(std::lround(deg * r.n / 360.f)) % r.n + r.n) % r.n, r.n, mouse.sx, mouse.sy);
                }
            }
        }
    }

    if (click && hit && target == mouse.target) {
        mouse.confirm_pending = true;
        mouse.confirm_at = std::max(now, mouse.stick_until) + milliseconds(100);
        NXLOG_D(kTag, "wheel mouse: click slot pane %s; confirm after selection", hit->name);
    }
    if (now < mouse.stick_until) {
        *lx = mouse.sx;
        *ly = mouse.sy;
    }
    if (mouse.confirm_pending && now >= mouse.confirm_at) {
        *press = play::Act::BtnA;
        mouse.confirm_pending = false;
    }
}

void mouse_stop() { mouse = {}; }

}  // namespace nxrt::games::pkp::wheel_touch
