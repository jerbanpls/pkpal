// SPDX-License-Identifier: GPL-3.0-or-later
// Touch input, mode 2: the camera distance by a two-finger pinch (pkp_touch_pinch.h). The game's camera distance is the right stick
// click, and it changes the distance only where the prompt list's camera flag is set (touch_guide::camera_flag: the game lists its camera
// distance prompt there; indoors, and outdoor zones). Elsewhere the click changes nothing or, beside a home, shows the habitat area (phone
// run: five clicks on open ground left the distance at 575), so a pinch sends nothing there.
// Which way a click goes is learned, not assumed: the click steps a cycle of eye to look-at distances (touch_world::view_distance;
// indoors 1840 -> 1380 -> 2208 -> 1840 in the house of that run, an outdoor zone presumably a two-value toggle). Every click whose
// effect is read (kCheckNs later) records the link "from -> to"; the links are kept for the session, forgotten only at a load in a
// camera zone (touch_guide::camera_flag 1) whose distance is not a known value (another area's camera: its first pinch learns again;
// outdoors, 575 outside a zone, keeps them). "The end of the range" only when the links from the distance close the cycle. One pinch is one step: to the nearest known distance beyond the current
// one in its direction (out = farther, in = nearer), by as many clicks along the known links as it takes (kClickGapNs apart). With no
// link from the current distance yet, the pinch sends one learning click (its direction may be wrong once; logged). A current distance
// that matches no known value while links are known (a wall pressing the camera in), a click with no effect, or a step that ends
// elsewhere than expected is logged; the last two forget the links.
// The current distance is read at the pinch; the port also reads it once each load or fade settled (the own controls shown kSettleNs
// after the game's HUD came back: a door never unloads the player, and the player's own load read 700 before the house was drawn).
// Like photo mode's pinch (input/pkp_touch_photo.cpp) it reads the spread of the two fingers, here its size since the pinch began.
#include "input/pkp_touch_pinch.h"
#include "input/pkp_touch_visibility.h"
#include "input/pkp_touch_world.h"
#include "ui/pkp_touch_guide.h"

#include <algorithm>
#include <cmath>

#include "nxrt/log.h"

namespace nxrt::games::pkp::touch_pinch {
namespace {

using touch_world::kMs;

constexpr const char* kTag = "touch";
constexpr float kPinchMm = 6.f;                  // the spread change that is a pinch's one step
constexpr float kSame = 0.03f;                   // two distances within this share are one value
constexpr size_t kLinks = 8;                     // links kept (a cycle has two or three; a new one past this replaces the oldest)
constexpr int kMaxClicks = 3;                    // the longest step (a cycle of four)
// A load's view is read once the own controls have been shown this long (the game's HUD back: the camera placed)
constexpr uint64_t kSettleNs = 1000 * kMs;
constexpr uint64_t kClickGapNs = 400 * kMs;      // between the clicks of one step (the game sees each as its own press)
constexpr uint64_t kClickLateNs = 2000 * kMs;    // a click due while the world is not up waits this long, then the rest is dropped
constexpr uint64_t kCheckNs = 800 * kMs;         // a step's effect read this long after its last click
constexpr uint64_t kLogWindowNs = 10000 * kMs;   // join / start / end / no click lines: at most kLogMax per window (a jittery second
constexpr int kLogMax = 24;                      // contact could start and end pinches every frame), the rest counted

struct Link { float from = 0, to = 0; };

struct State {
    play::GameHost* host = nullptr;
    Link links[kLinks];
    size_t n_links = 0, next_link = 0;
    bool live = false;
    bool pending = true;                         // a load or a fade since the last read: read once the controls are shown kSettleNs
    uint64_t shown_ns = 0;                       // the own controls shown since then (0: not shown)
    bool pinching = false, stepped = false;      // a pinch is on; it sent (or decided) its one step
    float start = 0.f;                           // the spread when it began, mm
    int clicks_left = 0;                         // a step's clicks still to send, the next one due then
    uint64_t click_due = 0;
    uint64_t check_ns = 0;                       // a step's effect is read then (0: none)
    float click_from = 0.f, expect = 0.f;        // the distance at the step, the one it should end at (0: learning: unknown)
    uint64_t log_window = 0;                     // the rate limit's window start, lines in it, lines left out since the last one
    int log_n = 0, log_skipped = 0;
};
State g;

bool may_log(uint64_t now) {   // rule 8: the count of what was left out is in the next line
    if (now - g.log_window >= kLogWindowNs) g.log_window = now, g.log_n = 0;
    if (g.log_n >= kLogMax) return ++g.log_skipped, false;
    ++g.log_n;
    if (g.log_skipped) NXLOG_I(kTag, "pinch: %d lines left out (rate limit)", g.log_skipped);
    g.log_skipped = 0;
    return true;
}

bool same(float a, float b) { return std::fabs(a - b) <= kSame * std::max(a, b); }
const Link* link_from(float d) {
    for (size_t i = 0; i < g.n_links; ++i)
        if (same(g.links[i].from, d)) return &g.links[i];
    return nullptr;
}
// The links from d come back to d: the whole cycle is known, so no value beyond the known ones exists.
bool closed(float d) {
    float v = d;
    for (int n = 0; n <= kMaxClicks; ++n) {
        const Link* l = link_from(v);
        if (!l) return false;
        if (same(v = l->to, d)) return true;
    }
    return false;
}
bool known(float d) {
    for (size_t i = 0; i < g.n_links; ++i)
        if (same(g.links[i].from, d) || same(g.links[i].to, d)) return true;
    return false;
}
void learn(float from, float to) {
    for (size_t i = 0; i < g.n_links; ++i)
        if (same(g.links[i].from, from)) {
            g.links[i].to = to;
            return;
        }
    g.links[g.n_links < kLinks ? g.n_links++ : g.next_link++ % kLinks] = {from, to};
}
void forget(const char* why) {
    if (g.n_links) NXLOG_I(kTag, "pinch: the %zu learned camera distance links forgotten (%s)", g.n_links, why);
    g.n_links = g.next_link = 0;
}

void click(const char* why) {
    if (!g.host) return;
    g.host->pulse(play::Act::BtnRStick);
    NXLOG_I(kTag, "pinch: click sent (btn_rstick, %s, %d more)", why, g.clicks_left);
}

// The step from d in the direction (out: farther): the nearest known value beyond d and the clicks along the links to it. 0 clicks:
// no target (the end of the range, as far as known); -1: a link on the way is not known.
int plan(float d, bool out, float* target) {
    *target = 0.f;
    for (size_t i = 0; i < g.n_links; ++i)
        for (const float v : {g.links[i].from, g.links[i].to}) {
            const bool beyond = out ? v > d && !same(v, d) : v < d && !same(v, d);
            if (beyond && (*target == 0.f || std::fabs(v - d) < std::fabs(*target - d))) *target = v;
        }
    if (*target == 0.f) return 0;
    float v = d;
    for (int n = 1; n <= kMaxClicks; ++n) {
        const Link* l = link_from(v);
        if (!l) return -1;
        v = l->to;
        if (same(v, *target)) return n;
    }
    return -1;
}

}  // namespace

void install(play::GameHost* host) { g.host = host; }

void tick(uint64_t now, bool player_live) {
    if (player_live != g.live) {
        g.live = player_live;
        g.pending = true;
        g.clicks_left = 0;
        g.check_ns = 0;
    }
    if (touch_visibility::real_hide()) g.pending = true;   // a door's load or a fade: the camera may have changed
    g.shown_ns = !touch_visibility::on() ? 0 : g.shown_ns ? g.shown_ns : now;
    if (g.pending && g.shown_ns && now - g.shown_ns >= kSettleNs) {
        if (const float d = touch_world::view_distance(); d > 0.f) {
            g.pending = false;
            NXLOG_I(kTag, "pinch: camera distance at load: eye to look-at %.0f (%s, camera flag %d, %zu links known)", d,
                    known(d) ? "a known value" : "not a known value", touch_guide::camera_flag(), g.n_links);
            if (!known(d) && touch_guide::camera_flag() == 1) forget("a load with another camera distance: an area whose values are not learned");
        }
    }
    if (g.clicks_left && now >= g.click_due) {
        if (g.live && touch_visibility::on()) {
            --g.clicks_left;
            click("next of a step");
            g.click_due = now + kClickGapNs;
            if (!g.clicks_left) g.check_ns = now + kCheckNs;
        } else if (now - g.click_due >= kClickLateNs) {
            NXLOG_I(kTag, "pinch: %d click(s) of a step dropped (the world was not up for %llu ms)", g.clicks_left,
                    static_cast<unsigned long long>(kClickLateNs / kMs));
            g.clicks_left = 0;
            g.check_ns = now + kCheckNs;
        }
    }
    if (g.check_ns && now >= g.check_ns) {
        g.check_ns = 0;
        const float d = touch_world::view_distance();
        if (same(d, g.click_from)) {
            NXLOG_I(kTag, "pinch: after the click eye to look-at %.0f -> %.0f: no change (camera flag %d)", g.click_from, d, touch_guide::camera_flag());
            if (g.expect != 0.f) forget("a step changed nothing");
        } else if (g.expect == 0.f) {
            learn(g.click_from, d);
            NXLOG_I(kTag, "pinch: after the click eye to look-at %.0f -> %.0f: link learned (%zu known)", g.click_from, d, g.n_links);
        } else {
            NXLOG_I(kTag, "pinch: after the step eye to look-at %.0f -> %.0f, expected %.0f: %s", g.click_from, d, g.expect,
                    same(d, g.expect) ? "as expected" : "unexpected");
            if (!same(d, g.expect)) forget("a step ended elsewhere");
        }
    }
}

void joined(uint64_t first, bool camera, uint64_t second, uint64_t now) {
    if (may_log(now))
        NXLOG_I(kTag, "world touch: pinch: finger %llu (%s) and finger %llu", static_cast<unsigned long long>(first),
                camera ? "turning the camera" : "undecided", static_cast<unsigned long long>(second));
}

void spread(float mm, uint64_t now) {
    if (!g.pinching) {
        g.pinching = true;
        g.stepped = false;
        g.start = mm;
        if (may_log(now))
            NXLOG_I(kTag, "pinch: start (spread %.1f mm, eye to look-at %.0f, camera flag %d)", mm, touch_world::view_distance(),
                    touch_guide::camera_flag());
        return;
    }
    if (g.stepped || std::fabs(mm - g.start) <= kPinchMm) return;
    g.stepped = true;
    const bool out = mm > g.start;
    const float d = touch_world::view_distance();
    const int flag = touch_guide::camera_flag();
    float target = 0.f;
    const int n = flag == 1 && d > 0.f && !g.clicks_left && !g.check_ns && g.host ? plan(d, out, &target) : 0;
    const char* why = flag != 1 ? "the click changes no camera distance here"
                      : d <= 0.f ? "no view"
                      : g.clicks_left || g.check_ns ? "a step still running"
                      : g.n_links && !known(d) ? "the distance is not a known value"
                      : n == 0 && closed(d) ? "the end of the range"
                      : nullptr;
    if (why) {
        if (may_log(now))
            NXLOG_I(kTag, "pinch: %s (spread %.1f -> %.1f mm, eye to look-at %.0f, camera flag %d): no click, %s", out ? "out" : "in",
                    g.start, mm, d, flag, why);
        return;
    }
    g.click_from = d;
    if (n > 0) {
        g.expect = target;
        g.clicks_left = n - 1;
        NXLOG_I(kTag, "pinch: %s (spread %.1f -> %.1f mm): eye to look-at %.0f -> %.0f, %d click(s)", out ? "out" : "in", g.start, mm,
                d, target, n);
    } else {   // no link from here yet: one click learns where it goes
        g.expect = 0.f;
        g.clicks_left = 0;
        NXLOG_I(kTag, "pinch: %s (spread %.1f -> %.1f mm): eye to look-at %.0f, no link from it yet: one learning click", out ? "out" : "in",
                g.start, mm, d);
    }
    click(n > 1 ? "first of a step" : n == 1 ? "a step" : "learning");
    g.click_due = now + kClickGapNs;
    if (!g.clicks_left) g.check_ns = now + kCheckNs;
}

void observe_click(uint64_t now) {
    if (g.clicks_left || g.check_ns) return;   // a pinch's step reads its own effect
    g.click_from = touch_world::view_distance();
    g.expect = 0.f;
    g.check_ns = now + kCheckNs;
    NXLOG_I(kTag, "pinch: a right stick click from another control: eye to look-at %.0f, read again in %llu ms (camera flag %d)",
            g.click_from, static_cast<unsigned long long>(kCheckNs / kMs), touch_guide::camera_flag());
}

void end(uint64_t now) {
    if (g.pinching && may_log(now)) NXLOG_I(kTag, "pinch: end (%s)", g.stepped ? "stepped" : "no step");
    g.pinching = false;
}

void reset() {   // the learned links stay: they belong to the game's camera, not to the touch mode
    play::GameHost* const host = g.host;
    Link links[kLinks];
    std::copy(std::begin(g.links), std::end(g.links), std::begin(links));
    const size_t n = g.n_links, next = g.next_link;
    g = State{};
    g.host = host;
    std::copy(std::begin(links), std::end(links), std::begin(g.links));
    g.n_links = n;
    g.next_link = next;
}

}  // namespace nxrt::games::pkp::touch_pinch
