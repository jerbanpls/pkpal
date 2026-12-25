// SPDX-License-Identifier: GPL-3.0-or-later
// Game layer, native touch: finger scrolling with inertia (pkp_menu_scroll.h).
// F is the wanted first row (float). While the finger is down F = F0 + rows moved (finger up = content up = later rows; rows = canvas
// pixels / the list's row pitch, so the same on every screen size). After the lift the velocity of its last kSampleNs (rows / s,
// capped at kMaxSpeed) carries F on, decaying with time constant kDecayS, until it drops below kMinSpeed or F reaches an end.
// Delivery, once a frame:
//   cursor list   the rounded F is asked as a direct select (select::request, which replaces a request not run yet: an absolute
//                 target, no queue of stale steps): scrolling down the row F + visible - 1, up the row F, in the cursor's column. The
//                 game scrolls the list so the index is in view, so its first row follows F.
//                 On a list whose selector has the slide animations (ui/pkp_smooth_scroll.h) no select is sent: the game thread scrubs the
//                 slide's animation to F every frame (the smooth mode); the scroll ends by easing F to a whole row (kSettleS) and putting
//                 the list at rest on it (a finger that lands on the moving list does the same). If the smooth mode cannot start or
//                 fails a check, the selects above take over from the current F.
//   no cursor     one d-pad down / up pulse per whole row owed, at most one per kPulseNs (the game's own scroll step). Also an unmapped
//                 screen (no_fling): the row is a fixed distance of finger travel, a drag up steps down (the lists' way), no inertia.
#include "ui/pkp_menu_scroll.h"
#include "ui/pkp_smooth_scroll.h"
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
constexpr float kSettleS = 0.07f;            // shifted lists: F eases to the whole row asked with this time constant
constexpr uint64_t kSettleMaxNs = 700 * kMs; // ... and the scroll ends after this at the latest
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
    bool shifting = false;                // cursor lists: the smooth mode (ui/pkp_smooth_scroll.h) runs this scroll
    float y_now = 0;                      // the finger's canvas y now
    bool settle = false;                  // shifting: no finger, no fling: F eases to the whole row
    uint64_t settle_ns = 0;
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
    // a finger that lands on a list that is still moving (a fling, the settling) continues from where the content is drawn
    const bool cont = g.on && g.shifting && !s.pulses && s.screen == g.list.screen;
    const float prev_f = g.f;
    g = State{};
    g.on = g.finger = true;
    g.list = s;
    g.y0 = g.y_now = y;
    g.last_ns = now_ns;
    if (!s.pulses) {
        const int rows_total = (s.count + s.cols - 1) / std::max(1, s.cols);
        g.last_max = std::max(0, rows_total - std::max(1, s.rows));
        g.f0 = static_cast<float>(std::clamp(snap.list_first_row, 0, g.last_max));
        g.asked = static_cast<int>(g.f0);
        // smooth list scroll (ui/pkp_smooth_scroll.h); on a failed check the row steps scroll
        g.shifting = smooth_scroll::begin(s.screen, snap.top.screen, snap.list.ptr, s.pitch, snap.list_first_row, cont ? std::clamp(prev_f, 0.f, static_cast<float>(g.last_max)) : g.f0);
        if (g.shifting && cont) g.f0 = std::clamp(prev_f, 0.f, static_cast<float>(g.last_max));
    }
    g.f = g.f0;
    g.samples.push_back({now_ns, y});
    NXLOG_I(kTag, "menu scroll: start %s class 0x%x mode %s pitch %.0f first row %.2f of %d%s", screens::kind_name(s.screen), snap.top.cls,
            s.pulses ? "pulses" : "select", s.pitch, g.f0, g.last_max, g.shifting ? ", rows follow the finger" : "");
}

void move(float y, uint64_t now_ns) {
    if (!g.on || !g.finger) return;
    set_f(g.f0 + (g.y0 - y) / g.list.pitch);
    g.y_now = y;
    if (g.shifting) smooth_scroll::set_target(g.f, y - g.y0);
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
    g.v = dt > 0.01f && !g.list.no_fling ? std::clamp((a.y - b.y) / g.list.pitch / dt, -kMaxSpeed, kMaxSpeed) : 0.f;
    g.last_ns = now_ns;
    if (std::fabs(g.v) < kMinSpeed) {
        g.v = 0.f;
        // a no-cursor page still sends the rows owed; a cursor list whose last ask has not run (or was refused) stays on until it has
        // run (frame stops it then), so a slow release does not stop a row short
        if (!g.list.pulses && !g.ticket) settle("lift");
        return;
    }
    NXLOG_D(kTag, "menu scroll: fling %.1f rows/s", g.v);
}

void stop(const char* why) {
    if (!g.on) return;
    smooth_scroll::end(why);
    NXLOG_I(kTag, "menu scroll: stop (%s) at row %.2f, %s %s", why, g.f, screens::kind_name(g.list.screen), g.list.pulses ? "pulses" : "select");
    g.on = false;
}

// The scroll is over (nothing more to ask): a shifted list eases F to the whole row first, so the shift goes back to 0 without a jump;
// a list that is not shifted, or whose rows could not be measured, stops at once.
void settle(const char* why) {
    if (!g.on || g.settle) return;
    if (!g.shifting || smooth_scroll::phase() != smooth_scroll::Phase::Active) {
        stop(why);
        return;
    }
    g.finger = false;
    g.v = 0.f;
    g.settle = true;
    g.settle_ns = g.last_ns;
    NXLOG_I(kTag, "menu scroll: settle (%s) from row %.2f", why, g.f);
}

bool active() { return g.on; }

void frame(play::GameHost* host, const touch_map::Snapshot& snap, uint64_t now_ns) {
    if (!g.on) return;
    if (snap.top.kind != g.list.screen || (!g.list.pulses && !snap.list.ptr) || (g.list.cls && snap.top.cls != g.list.cls) ||
        (g.list.screen_ptr && snap.top.screen != g.list.screen_ptr)) {
        stop("screen");
        return;
    }
    if (g.settle) {   // F eases to the whole row asked (never a new one: the nearest does not change on the way)
        const float dt = std::min((now_ns - g.last_ns) / 1e9f, 0.1f);
        const float target = static_cast<float>(std::clamp(static_cast<int>(std::lround(g.f)), 0, g.last_max));
        g.f += (target - g.f) * (1.f - std::exp(-dt / kSettleS));
        if (std::fabs(target - g.f) < 0.01f) g.f = target;
    } else if (!g.finger && g.v != 0.f) {   // the fling
        const float dt = std::min((now_ns - g.last_ns) / 1e9f, 0.1f);
        const float before = g.f;
        set_f(g.f + g.v * dt);
        g.v *= std::exp(-dt / kDecayS);
        if (std::fabs(g.v) < kMinSpeed) g.v = 0.f;
        if (g.f == before && dt > 0.f && !g.list.pulses) g.v = 0.f;   // clamped at an end
    }
    g.last_ns = now_ns;
    if (g.shifting && smooth_scroll::phase() == smooth_scroll::Phase::Failed) {   // a check failed: the row steps take over from here
        NXLOG_I(kTag, "menu scroll: the smooth mode failed (see the smooth: fallback line), row steps from row %.2f", g.f);
        smooth_scroll::end("fallback");
        g.shifting = g.settle = false;
        g.asked = -1;
    }
    if (g.shifting) {
        smooth_scroll::set_target(g.f, g.y_now - g.y0);
        if (g.settle) {   // the rows are at rest once F is the whole row and the game thread has put the list at rest on it
            const int row = std::clamp(static_cast<int>(std::lround(g.f)), 0, g.last_max);
            if (g.f == static_cast<float>(row)) smooth_scroll::request_rest();
            if (g.f == static_cast<float>(row) && smooth_scroll::phase() == smooth_scroll::Phase::Rest) stop("settled");
            else if (now_ns - g.settle_ns > kSettleMaxNs) stop("settled (timeout)");
        } else if (!g.finger && g.v == 0.f) {
            settle(std::lround(g.f) <= 0 || std::lround(g.f) >= g.last_max ? "end" : "settled");
        }
        return;
    }
    if (g.list.pulses) {
        const int want = static_cast<int>(std::lround(g.f));
        if (want != g.sent && now_ns >= g.pulse_ns) {
            const bool down = want > g.sent;
            host->pulse(down ? Act::DpadDown : Act::DpadUp);
            g.sent += down ? 1 : -1;
            g.pulse_ns = now_ns + kPulseNs;
            NXLOG_D(kTag, "menu scroll: %s class 0x%x row %.2f -> pulse %s", screens::kind_name(g.list.screen), snap.top.cls, g.f,
                    down ? "down" : "up");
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
