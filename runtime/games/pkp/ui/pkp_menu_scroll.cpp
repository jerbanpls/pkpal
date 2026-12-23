// SPDX-License-Identifier: GPL-3.0-or-later
// Game layer, native touch: finger scrolling with inertia (pkp_menu_scroll.h).
// F is the wanted first row (float). While the finger is down F = F0 + rows moved (finger up = content up = later rows; rows = canvas
// pixels / the list's row pitch, so the same on every screen size). After the lift the velocity of its last kSampleNs (rows / s,
// capped at kMaxSpeed) carries F on, decaying with time constant kDecayS, until it drops below kMinSpeed or F reaches an end.
// Delivery, once a frame:
//   cursor list   the rounded F is asked as a direct select (select::request, which replaces a request not run yet: an absolute
//                 target, no queue of stale steps): scrolling down the row F + visible - 1, up the row F, in the cursor's column. The
//                 game scrolls the list so the index is in view, so its first row follows F.
//   no cursor     one d-pad down / up pulse per whole row owed, at most one per kPulseNs (the game's own scroll step).
#include "ui/pkp_menu_scroll.h"
#include "ui/pkp_select.h"

#include <algorithm>
#include <cmath>
#include <deque>

#include "nxrt/log.h"

namespace nxrt::games::pkp::menu_scroll {
namespace {

using play::Act;

constexpr const char* kTag = "touch";
constexpr uint64_t kMs = 1000000;
constexpr uint64_t kSampleNs = 80 * kMs;     // the fling's velocity: the finger's last 80 ms
constexpr float kMaxSpeed = 25.f;            // rows / s, a fling's cap (a flick across the whole picture is about 40)
constexpr float kMinSpeed = 2.f;             // rows / s: below it a fling stops, and a lift slower than it flings nothing
constexpr float kDecayS = 0.35f;             // the fling's velocity e-folds in this time (about 1 s to stop from the cap)
constexpr uint64_t kPulseNs = 150 * kMs;     // no-cursor pages: a d-pad pulse, its release and the game's step
constexpr float kPulseLead = 2.f;            // no-cursor pages: F runs at most this many rows ahead of the pulses sent (no end is known)
constexpr int kMaxRefused = 30;              // cursor lists: refused asks in a row (one a frame: about 0.5 to 1 s) that stop the scroll

struct Sample { uint64_t t; float y; };

struct State {
    bool on = false, finger = false;
    touch_map::Scroll list;
    float y0 = 0, f0 = 0, f = 0, v = 0;   // finger start (canvas y), F at the start, F now, fling speed (rows / s)
    int last_max = 0;                     // cursor lists: the largest first row (the list's end in view)
    std::deque<Sample> samples;
    int asked = -1;                       // cursor lists: the first row last asked
    bool down = true;                     // cursor lists: the way the last ask went (a row asked again keeps it)
    uint32_t ticket = 0;                  // cursor lists: that ask's select (refused or replaced: asked again next frame)
    int refused = 0;                      // cursor lists: asks refused in a row (kMaxRefused: the list takes none, the scroll stops)
    int sent = 0;                         // no-cursor pages: rows sent as pulses
    uint64_t last_ns = 0, pulse_ns = 0;
};
State g;

float clamp_f(float f) {
    if (g.list.pulses) return std::clamp(f, g.sent - kPulseLead, g.sent + kPulseLead);
    return std::clamp(f, 0.f, static_cast<float>(g.last_max));
}

void set_f(float f) { g.f = clamp_f(f); }

}  // namespace

void start(const touch_map::Scroll& s, const touch_map::Snapshot& snap, float y, uint64_t now_ns) {
    g = State{};
    g.on = g.finger = true;
    g.list = s;
    g.y0 = y;
    g.last_ns = now_ns;
    if (!s.pulses) {
        const int rows_total = (s.count + s.cols - 1) / std::max(1, s.cols);
        g.last_max = std::max(0, rows_total - std::max(1, s.rows));
        g.f0 = static_cast<float>(std::clamp(snap.list_first_row, 0, g.last_max));
        g.asked = static_cast<int>(g.f0);
    }
    g.f = g.f0;
    g.samples.push_back({now_ns, y});
    NXLOG_D(kTag, "menu scroll: start list %s pitch %.0f first row %.0f of %d", screens::kind_name(s.screen), s.pitch, g.f0, g.last_max);
}

void move(float y, uint64_t now_ns) {
    if (!g.on || !g.finger) return;
    set_f(g.f0 + (g.y0 - y) / g.list.pitch);
    g.samples.push_back({now_ns, y});
    while (g.samples.size() > 2 && now_ns - g.samples.front().t > kSampleNs) g.samples.pop_front();
}

void lift(uint64_t now_ns) {
    if (!g.on || !g.finger) return;
    g.finger = false;
    while (g.samples.size() > 2 && now_ns - g.samples.front().t > kSampleNs) g.samples.pop_front();
    const Sample& a = g.samples.front();
    const Sample& b = g.samples.back();
    const float dt = (b.t - a.t) / 1e9f;
    g.v = dt > 0.01f ? std::clamp((a.y - b.y) / g.list.pitch / dt, -kMaxSpeed, kMaxSpeed) : 0.f;
    g.last_ns = now_ns;
    if (std::fabs(g.v) < kMinSpeed) {
        g.v = 0.f;
        // a no-cursor page still sends the rows owed; a cursor list whose last ask has not run (or was refused) stays on until it has
        // run (frame stops it then), so a slow release does not stop a row short
        if (!g.list.pulses && !g.ticket) stop("lift");
        return;
    }
    NXLOG_D(kTag, "menu scroll: fling %.1f rows/s", g.v);
}

void stop(const char* why) {
    if (!g.on) return;
    NXLOG_D(kTag, "menu scroll: stop (%s) at row %.2f", why, g.f);
    g.on = false;
}

bool active() { return g.on; }

void frame(play::GameHost* host, const touch_map::Snapshot& snap, uint64_t now_ns) {
    if (!g.on) return;
    if (snap.top.kind != g.list.screen || (!g.list.pulses && !snap.list.ptr)) {
        stop("screen");
        return;
    }
    if (!g.finger && g.v != 0.f) {   // the fling
        const float dt = std::min((now_ns - g.last_ns) / 1e9f, 0.1f);
        const float before = g.f;
        set_f(g.f + g.v * dt);
        g.v *= std::exp(-dt / kDecayS);
        if (std::fabs(g.v) < kMinSpeed) g.v = 0.f;
        if (g.f == before && dt > 0.f && !g.list.pulses) g.v = 0.f;   // clamped at an end
    }
    g.last_ns = now_ns;
    if (g.list.pulses) {
        const int want = static_cast<int>(std::lround(g.f));
        if (want != g.sent && now_ns >= g.pulse_ns) {
            const bool down = want > g.sent;
            host->pulse(down ? Act::DpadDown : Act::DpadUp);
            g.sent += down ? 1 : -1;
            g.pulse_ns = now_ns + kPulseNs;
            NXLOG_D(kTag, "menu scroll: row %.2f -> pulse %s", g.f, down ? "down" : "up");
        }
        if (!g.finger && g.v == 0.f && want == g.sent) stop("settled");
        return;
    }
    // A select the list refused (its cursor took no input for a moment: an entry page's slide, the list's own scroll step) or one a
    // later request replaced moved nothing: the row is asked again, or the list stops short of the finger.
    if (g.ticket && select::poll(g.ticket) == select::Result::Refused) {
        if (++g.refused > kMaxRefused) {
            stop("the list takes no input");
            return;
        }
        NXLOG_D(kTag, "menu scroll: row %d not taken, asked again", g.asked);
        g.asked = -1;
    } else if (g.ticket && select::poll(g.ticket) == select::Result::Done) {
        g.refused = 0;
    }
    if (g.ticket && select::poll(g.ticket) != select::Result::Pending) g.ticket = 0;
    const int want = static_cast<int>(std::lround(g.f));
    if (want != g.asked) {
        const int cols = std::max(1, g.list.cols), rows = std::max(1, g.list.rows);
        if (g.asked >= 0) g.down = want > g.asked;
        const int row = g.down ? want + rows - 1 : want;
        const int col = snap.list.selected >= 0 ? snap.list.selected % cols : 0;
        const int index = std::clamp(row * cols + col, 0, g.list.count - 1);
        g.ticket = select::request({select::Family::Selector, g.list.screen, 0, index});
        NXLOG_D(kTag, "menu scroll: row %.2f -> index %d", g.f, index);
        g.asked = want;
    }
    if (!g.finger && g.v == 0.f && !g.ticket) stop(want <= 0 || want >= g.last_max ? "end" : "settled");
}

}  // namespace nxrt::games::pkp::menu_scroll
