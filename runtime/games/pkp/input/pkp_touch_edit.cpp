// SPDX-License-Identifier: GPL-3.0-or-later
// Game layer, touch mode 2: the layout editor (pkp_touch_edit.h). A finger on a round button selects it and, once it moved kMmStart, drags it;
// the bar has Smaller and Bigger for the selected one, Snap, Reset (asks: a second tap does it) and Done. Every change is saved at the lift.
// One finger at a time. The bar sits below the app's own menu button, moved down until it covers no button's automatic place.
// Logs under "touch": "edit layout: open / closed (<why>)", and touch_layout's "touch layout: saved".
#include "input/pkp_touch_edit.h"
#include "input/pkp_touch_controls.h"
#include "input/pkp_touch_mode.h"
#include "ui/pkp_touch_feedback.h"

#include <algorithm>
#include <atomic>
#include <cmath>

#include "nxrt/log.h"

namespace nxrt::games::pkp::touch_edit {
namespace {

using touch_layout::Circle;
using touch_layout::Id;
using touch_layout::kButtons;
using touch_layout::kIds;

constexpr uint32_t kAppSnap = 5;               // GameHost::app_message what: 0x8105, 1 on, 0 off
constexpr float kMmBarW = 17.f, kMmBarH = 9.f, kMmGap = 2.f, kMmBarTop = 14.f;   // the bar's buttons, their gap, the highest it sits
constexpr float kMmText = 2.4f, kMmStart = 1.5f;   // the texts' height; the travel that turns a tap into a drag
constexpr float kGrid = 0.02f;                 // Snap's step, of the picture's width and height (as the app's editor)
constexpr float kResize = 1.1f;
constexpr uint32_t kAccent = 0x9270e8ff, kPanel = 0x1e1e1ed8, kLight = 0xffffffff, kOutline = 0xffffffd0, kGridLine = 0xffffff28;
constexpr const char* kHint = "Drag a button to move it.\nTap one, then Smaller or Bigger.";

enum Button { Smaller, Bigger, Snap, Reset, Done, kBar };
enum class Grab : uint8_t { None, Drag, Bar, Empty };   // what the finger holds; Empty: it landed on nothing

struct State {
    std::atomic<bool> active{false}, snap{true}, ask_reset{false};
    std::atomic<int> selected{-1};   // the round button (-1 none)
    // main thread
    play::GameHost* host = nullptr;
    uint64_t start_ns = 0, ended_ns = 0;
    Grab grab = Grab::None;
    uint64_t finger = 0;
    int bar = -1;                    // the bar's button under the finger
    bool moved = false;
    float dx = 0.f, dy = 0.f;        // from the finger to the dragged button's centre when it landed (picture heights)
};
State g;

struct Rect { float x0, y0, x1, y1; };

// The bar's buttons (picture heights): one row, two on a picture too narrow for it.
void bar_rects(float aspect, float mm_per_height, Rect out[kBar]) {
    const float k = 1.f / mm_per_height, w = kMmBarW * k, h = kMmBarH * k, gap = kMmGap * k;
    const int per_row = static_cast<float>(kBar) * (w + gap) + gap <= aspect ? kBar : 3, rows = (kBar + per_row - 1) / per_row;
    Circle at[kIds];
    float hud[4];
    touch_layout::automatic(aspect, mm_per_height, touch_controls::move_hud(hud) ? hud : nullptr, at);
    const float half = 0.5f * (static_cast<float>(per_row) * (w + gap) - gap), height = static_cast<float>(rows) * (h + gap) - gap;
    const auto covered = [&](float top) {
        return std::any_of(at, at + kButtons, [&](const Circle& c) {
            const float dx = std::max(std::fabs(c.x - 0.5f * aspect) - half, 0.f), dy = std::max({top - c.y, c.y - top - height, 0.f});
            return std::hypot(dx, dy) < c.r;
        });
    };
    float top = kMmBarTop * k;
    while (covered(top) && top + height + gap < 1.f - gap) top += gap;
    if (covered(top)) top = kMmBarTop * k;
    for (int i = 0; i < kBar; ++i) {
        const int row = i / per_row, in_row = std::min(per_row, kBar - row * per_row);
        const float x0 = 0.5f * aspect - 0.5f * (static_cast<float>(in_row) * (w + gap) - gap) + static_cast<float>(i % per_row) * (w + gap);
        const float y0 = top + static_cast<float>(row) * (h + gap);
        out[i] = {x0, y0, x0 + w, y0 + h};
    }
}

int bar_at(float x, float y, float aspect) {
    Rect r[kBar];
    bar_rects(aspect, touch_controls::mm_per_height(), r);
    for (int i = 0; i < kBar; ++i)
        if (x >= r[i].x0 && x <= r[i].x1 && y >= r[i].y0 && y <= r[i].y1) return i;
    return -1;
}

void circles(float aspect, Circle out[kIds]) {
    float hud[4];
    touch_layout::place_all(aspect, touch_controls::mm_per_height(), touch_controls::move_hud(hud) ? hud : nullptr, out);
}

void put(int id, float aspect, float x, float y, float scale) {
    float hud[4];
    touch_layout::put(static_cast<Id>(id), aspect, touch_controls::mm_per_height(), touch_controls::move_hud(hud) ? hud : nullptr, x, y, scale);
}

void press_bar(int i, float aspect, uint64_t now) {
    const int sel = g.selected.load(std::memory_order_relaxed);
    const bool asked = g.ask_reset.exchange(i == Reset && !g.ask_reset.load(std::memory_order_relaxed), std::memory_order_relaxed);
    switch (i) {
        case Smaller:
        case Bigger: {
            if (sel < 0) return;
            Circle at[kIds];
            circles(aspect, at);
            const float scale = touch_layout::scale_of(static_cast<Id>(sel), aspect);
            put(sel, aspect, at[sel].x, at[sel].y, i == Bigger ? scale * kResize : scale / kResize);
            return touch_layout::save();
        }
        case Snap: {
            const bool on = !g.snap.load(std::memory_order_relaxed);
            g.snap.store(on, std::memory_order_relaxed);
            if (g.host) g.host->app_message(kAppSnap, on ? 1 : 0);
            return;
        }
        case Reset:
            if (!asked) return;
            g.selected.store(-1, std::memory_order_relaxed);
            touch_layout::clear(aspect);
            return touch_layout::save();
        default: return end("done", now);
    }
}

void landed(const play::Finger& f, float aspect) {
    const float x = f.down_u * aspect, y = f.down_v;
    g.finger = f.id, g.moved = false;
    if (g.bar = bar_at(x, y, aspect); g.bar >= 0) {
        g.grab = Grab::Bar;
        return;
    }
    Circle at[kIds];
    circles(aspect, at);
    int best = -1;
    float best_d = 1e9f;
    for (int i = 0; i < static_cast<int>(kButtons); ++i)
        if (const float d = std::hypot(x - at[i].x, y - at[i].y); d <= at[i].r && d < best_d) best = i, best_d = d;
    g.selected.store(best, std::memory_order_relaxed);   // a landing on nothing clears the selection
    g.ask_reset.store(false, std::memory_order_relaxed);
    g.grab = best < 0 ? Grab::Empty : Grab::Drag;
    if (best < 0) return;
    g.dx = at[best].x - x, g.dy = at[best].y - y;
    feedback::tap(1, touch_layout::name(static_cast<Id>(best)));
}

void drag(const play::Finger& f, float aspect) {
    if (!g.moved && std::hypot((f.u - f.down_u) * aspect, f.v - f.down_v) * touch_controls::mm_per_height() < kMmStart) return;
    g.moved = true;
    float x = f.u * aspect + g.dx, y = f.v + g.dy;
    if (g.snap.load(std::memory_order_relaxed)) {
        x = std::round(x / (kGrid * aspect)) * kGrid * aspect;
        y = std::round(y / kGrid) * kGrid;
    }
    const int sel = g.selected.load(std::memory_order_relaxed);
    put(sel, aspect, x, y, touch_layout::scale_of(static_cast<Id>(sel), aspect));
}

}  // namespace

bool active() { return g.active.load(std::memory_order_relaxed); }

uint64_t ended_ns() { return g.ended_ns; }

void begin(play::GameHost* host, bool snap, uint64_t now) {
    if (!touch_mode::visuals()) {
        NXLOG_W("touch", "edit layout: asked for while the own controls are off: ignored");
        return;
    }
    if (active()) return;
    g.host = host;
    g.start_ns = now;
    g.grab = Grab::None;
    g.selected.store(-1), g.ask_reset.store(false), g.snap.store(snap);
    g.active.store(true);
    NXLOG_I("touch", "edit layout: open (snap %d)", snap ? 1 : 0);
}

void end(const char* why, uint64_t now) {
    if (!g.active.exchange(false)) return;
    if (g.grab == Grab::Drag && g.moved) touch_layout::save();   // closed under a finger that was dragging
    g.grab = Grab::None;
    g.ended_ns = now;
    NXLOG_I("touch", "edit layout: closed (%s)", why);
}

void frame(const play::Finger* f, size_t n, uint64_t now) {
    for (size_t i = 0; i < n && active(); ++i) {
        const play::Finger& fi = f[i];
        if (fi.down_ns < g.start_ns || fi.aspect <= 0.f) continue;   // landed before the editor opened
        if (g.grab == Grab::None) {
            if (fi.canceled) continue;
            landed(fi, fi.aspect);
        } else if (fi.id != g.finger) {
            continue;
        }
        if (g.grab == Grab::Drag) drag(fi, fi.aspect);
        if (fi.down) continue;
        const Grab was = g.grab;
        g.grab = Grab::None;
        if (was == Grab::Drag && g.moved) touch_layout::save();
        if (was == Grab::Bar && !fi.canceled && bar_at(fi.u * fi.aspect, fi.v, fi.aspect) == g.bar) {
            feedback::tap(1, "edit layout");
            press_bar(g.bar, fi.aspect, now);
        }
    }
}

void draw(gfx::OverlayCanvas& c, const Circle at[kIds]) {
    const float w = c.width(), h = c.height(), px = c.px_per_mm(), line_scale = std::max(1.f, h / 1080.f), size = kMmText * px;
    const bool snap = g.snap.load(std::memory_order_relaxed);
    if (snap)
        for (float t = kGrid; t < 1.f - 0.5f * kGrid; t += kGrid) c.line(t * w, 0.f, t * w, h, kGridLine), c.line(0.f, t * h, w, t * h, kGridLine);
    const int sel = g.selected.load(std::memory_order_relaxed);
    for (int i = 0; i < static_cast<int>(kButtons); ++i) {
        const float x = at[i].x * h, y = at[i].y * h, r = at[i].r * h;
        c.rect(x - r, y - r, x + r, y + r, i == sel ? kAccent : kOutline, (i == sel ? 0.7f : 0.3f) * px / line_scale, r);
    }
    Rect bar[kBar];
    bar_rects(w / h, h / px, bar);
    const char* const labels[kBar] = {"Smaller", "Bigger", snap ? "Snap: on" : "Snap: off", g.ask_reset.load(std::memory_order_relaxed) ? "Reset all?" : "Reset", "Done"};
    for (int i = 0; i < kBar; ++i) {
        const Rect& r = bar[i];
        const bool idle = (i == Smaller || i == Bigger) && sel < 0;   // nothing selected: these two do nothing
        c.fill(r.x0 * h, r.y0 * h, r.x1 * h, r.y1 * h, i == Done ? kAccent : kPanel, 0.3f * (r.y1 - r.y0) * h);
        c.text(0.5f * (r.x0 + r.x1) * h - 0.5f * c.text_width(labels[i], size), 0.5f * (r.y0 + r.y1) * h - 0.5f * size, idle ? 0xffffff70u : kLight, labels[i], size);
    }
    const float tw = c.text_width(kHint, size), pad = 0.4f * size, hx = 0.5f * (w - tw), hy = bar[kBar - 1].y1 * h + kMmGap * px;
    c.fill(hx - pad, hy - pad, hx + tw + pad, hy + 2.f * size + pad, kPanel, 0.5f * size + pad);
    c.text(hx, hy, kLight, kHint, size);
}

}  // namespace nxrt::games::pkp::touch_edit
