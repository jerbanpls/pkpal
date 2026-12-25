// SPDX-License-Identifier: GPL-3.0-or-later
// Game layer, native touch: a menu list whose slide the finger scrubs (pkp_smooth_scroll.h).
//
// What the game does: kSelSet only snaps the list to a rest state (9..12). The d-pad's
// move calls kSelSetFirst(selector, new first row, 0), which stores the first row, picks a transition state 1..8 and plays that state's
// layout animation (the slide of one row) on the selector's animator; the animator applies a dirty animation frame before it advances
// a playing one. So a stopped animation whose frame is set (and dirty) every game frame, before the frame's update, is a pose of the
// slide: F = n + u (n whole rows, 0 <= u < 1) is the slide of row n -> n + 1 at the fraction u of its frames.
// Per game frame, from the wanted first row F:
//   a) n changed (or the start): the list is put at rest on n (kSelSet with an index that brings row n to the top, the changed callback:
//      rows rebound, pose snapped). Never kSelSet while a slide is being scrubbed.
//   b) u > 0: once per n, kSelSetFirst(n + 1, 0) and the callback start the slide of n -> n + 1 (the animation plays from its first
//      frame); then every frame its playing bits are cleared and its frame is set to start + u' (end - start), dirty.
//   c) u back to 0: rest on n again.
//   d) the finger up / the fling over: the caller eases F to a whole row and asks for rest (request_rest): rest on it, the selector ends
//      in a rest state with the cursor in view and no animation playing.
// u' is u through the inverse of the curve frame -> drawn displacement, learned at run time from a row pane's drawn y (the animation's
// keys may be eased): linear until 8 of its 16 bins hold samples. Only for a transition that was first sampled near its start or end.
// Every guest read is checked (guest::ok) and every guest call is on the game thread, with the scratch stack, as pkp_select.cpp does
// them. Any check that fails logs "smooth: fallback" once and leaves the list to the row steps (phase Failed).
//
// Log formats (info, tag "touch"; one example each):
//   smooth: start settings sel 0x7a... screen 0x7a... anim_on 1 state 9 first 0 index 0 noinput 0 rows 3 cols 1 count 9 maxfirst 6 pitch 190 owner 0x.. liststate 0 animator 0x.. anims 4 ids [-1 1 2 3 4 1 2 3 4 1 1 2 3]
//   smooth: transition n 3 state 1 anim_id 1 idx 0 anim 0x.. start 0.0 end 30.0 speed 1.00 flags 0x1 frame 0.0 first 4
//   smooth: t 123 F 3.250 n 3 u 0.250 state 1 frac 0.250 frame 7.50 flags 0x8 ya 172.0 yb 362.0 fy -35.2 dt 16.7 liststate 0 noinput 0
//   smooth: stop (settled) settings state 9 first 4 index 4
//   smooth: fallback (reason) settings
//   smooth: curve learned (8 of 16 bins) ...
#include "ui/pkp_smooth_scroll.h"
#include "core/pkp_guest.h"
#include "core/pkp_layout.h"
#include "ui/pkp_menu_picture.h"
#include "ui/pkp_touch_map.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>

#include "nxrt/log.h"

namespace nxrt::games::pkp::smooth_scroll {
namespace {

using guest::ok;
using guest::rd;
using guest::wr;
using menu_picture::name_hash;
using menu_picture::Pane;
using screens::Kind;
using Clock = std::chrono::steady_clock;

constexpr const char* kTag = "touch";
constexpr int kMaxRoots = 48;
constexpr int kBins = 16;
constexpr int kMinBins = 8;
constexpr int kMaxLogLines = 600;      // per-frame lines per scroll
constexpr int kMaxBlocked = 60;        // game frames a list that takes no input is waited for
constexpr uint64_t kSelBytes = 0xb0;   // the selector fields read are below this
constexpr float kEps = 1e-3f;

// What a list's row root panes are: the layout of the row instances and the root pane's name; top: the first row's y at rest.
struct Spec {
    uint32_t lay = 0, name = 0;
    bool by_head = false;
    float top = 0;
};
bool spec_of(Kind k, Spec* s) {
    switch (k) {
        case Kind::Settings: *s = {layout::kLaySettingsRow, layout::kNameSettingsRow, false, layout::kSettingsTop}; return true;
        case Kind::Challenges: *s = {layout::kLayChallengeCard, 0, true, layout::kChallengeTop}; return true;
        case Kind::Shop: *s = {layout::kLayShopCard, layout::kNameShopCard, false, layout::kShopTop}; return true;
        default: return false;
    }
}

struct Curve {   // frame fraction -> drawn displacement (rows), bin averages
    float sum[kBins + 1] = {};
    int cnt[kBins + 1] = {};
    bool ready = false;
    float u[kBins + 2] = {}, p[kBins + 2] = {};
    int n = 0;
    void add(float frac, float disp) {
        const int b = std::clamp(static_cast<int>(std::lround(frac * kBins)), 0, kBins);
        sum[b] += disp;
        ++cnt[b];
    }
    // The monotone table from the bins: (0, 0), the bins with samples, (1, 1).
    bool build() {
        int filled = 0;
        for (int b = 1; b < kBins; ++b) filled += cnt[b] > 0;
        if (filled < kMinBins) return false;
        n = 0;
        u[n] = 0.f, p[n++] = 0.f;
        for (int b = 1; b < kBins; ++b)
            if (cnt[b] > 0) u[n] = static_cast<float>(b) / kBins, p[n] = std::clamp(sum[b] / cnt[b], p[n - 1], 1.f), ++n;
        u[n] = 1.f, p[n++] = 1.f;
        ready = true;
        return true;
    }
    // The frame fraction whose drawn displacement is `want` (rows, 0..1).
    float inverse(float want) const {
        want = std::clamp(want, 0.f, 1.f);
        if (!ready) return want;
        for (int i = 0; i + 1 < n; ++i)
            if (want <= p[i + 1]) {
                const float dp = p[i + 1] - p[i];
                return dp > 1e-4f ? u[i] + (u[i + 1] - u[i]) * (want - p[i]) / dp : u[i + 1];
            }
        return 1.f;
    }
};

struct Shared {
    std::atomic<bool> armed{false}, rest_req{false}, cleanup{false};
    std::atomic<uint32_t> session{0};
    std::atomic<float> f{0}, finger_y{0};
    std::atomic<int> phase{static_cast<int>(Phase::Idle)};
    std::mutex m;
    // under m: the arming (main thread) and the row roots (main thread's picture)
    Kind kind = Kind::None;
    uint64_t screen = 0, sel = 0;
    float pitch = 190.f;
    int first_row = 0;
    uint64_t roots[kMaxRoots] = {};
    int n_roots = 0;
    uint64_t base = 0;
};
Shared g;

// The game thread's own state.
struct Game {
    uint32_t session = 0;
    bool inited = false, failed = false, trans = false, curve_on = false;
    Kind kind = Kind::None;
    uint64_t screen = 0, sel = 0, anim = 0;
    Spec spec;
    float pitch = 190.f;
    int rows = 1, cols = 1, count = 0, max_first = 0, cur_n = -1, state = 0, blocked = 0, lines = 0;
    float anim_start = 0, anim_end = 0, last_frac = -1.f;
    uint64_t ref_a = 0, ref_b = 0;
    Clock::time_point t0{}, last{};
    // the curve sample of this transition
    bool anchored = false;
    float anchor_frac = 0, anchor_y = 0, prev_y = 0;
    bool prev_y_ok = false;
};
Game t;
Curve curves[3];   // Settings, Challenges, Shop: learned for the run

int curve_index(Kind k) { return k == Kind::Settings ? 0 : k == Kind::Challenges ? 1 : 2; }

// ---- reads ----

int32_t sel_i32(uint64_t off) { return rd<int32_t>(t.sel + off); }

// A pane's drawn rect (canvas px) from its world matrix, as the game's update left it (this runs before the next update: the pose of
// the frame the last tick set). False when it cannot be read.
bool pane_y(uint64_t pane, float* y0, float* y1) {
    if (!pane || !ok(pane, 400) || !ok(pane + layout::kPaneWorld, 8)) return false;
    const uint64_t mp = rd<uint64_t>(pane + layout::kPaneWorld);
    if (!ok(mp, 64)) return false;
    float m[16];
    std::memcpy(m, reinterpret_cast<const void*>(mp), sizeof m);
    for (float v : m)
        if (!std::isfinite(v)) return false;
    Pane p;
    if (!menu_picture::rect_of(pane, m, &p)) return false;
    *y0 = p.y0;
    *y1 = p.y1;
    return true;
}

void pick_refs(const uint64_t* roots, int n) {
    if (t.ref_a && t.ref_b) return;
    float best_a = 1e9f, best_b = 1e9f;
    for (int i = 0; i < n; ++i) {
        float y0, y1;
        if (!pane_y(roots[i], &y0, &y1) || !menu_picture::pane_drawn_shown(roots[i])) continue;
        if (std::fabs(y0 - t.spec.top) < best_a) best_a = std::fabs(y0 - t.spec.top), t.ref_a = roots[i];
    }
    for (int i = 0; i < n; ++i) {
        float y0, y1;
        if (roots[i] == t.ref_a || !pane_y(roots[i], &y0, &y1) || !menu_picture::pane_drawn_shown(roots[i])) continue;
        if (std::fabs(y0 - (t.spec.top + t.pitch)) < best_b) best_b = std::fabs(y0 - (t.spec.top + t.pitch)), t.ref_b = roots[i];
    }
}

// ---- failure ----

void set_phase(Phase p) { g.phase.store(static_cast<int>(p), std::memory_order_release); }

void fail(const char* why) {
    if (!t.failed) NXLOG_I(kTag, "smooth: fallback (%s) %s", why, screens::kind_name(t.kind));
    t.failed = true;
    t.trans = false;
    set_phase(Phase::Failed);
}

// ---- the game's own steps ----

// Rest on row n: kSelSet with an index that brings row n to the top (the nearest row view that has it), then the changed callback (rows
// rebound, pose snapped). Null: done. Otherwise why not ("no input" is retried by the caller).
const char* rest_at(::Ctx* c, int n) {
    if (!ok(t.sel, kSelBytes)) return "selector";
    if (rd<uint8_t>(t.sel + layout::kSelNoInput)) return "no input";
    const int first = sel_i32(layout::kSelFirstRow), idx = sel_i32(layout::kSelIndex);
    const int col = idx >= 0 ? idx % t.cols : 0;
    int row;
    if (first < n) row = n + t.rows - 1;       // the view moves down to row n: the index on its last row
    else if (first > n) row = n;               // the view moves up to row n: the index on its first row
    else row = std::clamp(idx / t.cols, n, n + t.rows - 1);   // already there: the cursor stays in view
    const int index = std::clamp(row * t.cols + col, 0, t.count - 1);
    const uint64_t sp = guest::scratch(c);
    const auto good = [&] {
        const int s = sel_i32(layout::kSelScroll);
        return sel_i32(layout::kSelFirstRow) == n && s >= 9 && s <= 12;
    };
    guest::call(c, g.base + layout::kSelSet, t.sel, static_cast<uint64_t>(index), 0, 0, 0, sp);
    if (!good() && index == idx && t.count > 1) {   // the same index may do nothing: through another one
        const int other = index + t.cols < t.count ? index + t.cols : index - t.cols >= 0 ? index - t.cols : index == 0 ? 1 : index - 1;
        guest::call(c, g.base + layout::kSelSet, t.sel, static_cast<uint64_t>(other), 0, 0, 0, sp);
        guest::call(c, g.base + layout::kSelSet, t.sel, static_cast<uint64_t>(index), 0, 0, 0, sp);
    }
    const uint64_t cb = rd<uint64_t>(t.sel + layout::kSelCallback), owner = rd<uint64_t>(t.sel + layout::kSelOwner);
    if (cb && ok(owner, layout::kListWidgetState + 4)) guest::call(c, cb, owner, rd<uint64_t>(t.sel + layout::kSelArg), 0, 0, 0, sp);
    return good() ? nullptr : "rest readback";
}

// The animation of this transition state (the animator's vector entry for the state's animation id), validated; null: why not.
const char* find_anim(::Ctx* c, int state, uint64_t* out) {
    const uint64_t animator = rd<uint64_t>(t.sel + layout::kSelAnimator);
    if (!ok(animator + layout::kAnimVec, 16)) return "animator";
    const int32_t id = sel_i32(layout::kSelAnimIds + 4 * static_cast<uint64_t>(state));
    if (id < 0) return "anim id";
    // animator +0x10 points to the vector object {array, count, capacity} (seen on a phone: {ptr, 5, 5})
    const uint64_t vec = rd<uint64_t>(animator + layout::kAnimVec);
    if (!ok(vec, 16)) return "anim vector object";
    const uint64_t arr = rd<uint64_t>(vec), w2 = rd<uint64_t>(vec + 8);
    const uint64_t count = w2 < 4096 ? w2 : (w2 > arr && w2 - arr < 4096 * 8 ? (w2 - arr) / 8 : 0);   // {array, count} or {begin, end}
    if (!count || !ok(arr, count * 8)) {
        static bool dumped = false;
        if (!dumped && ok(animator, 0x80)) {   // once: what the animator looks like (the vector's place is not confirmed)
            dumped = true;
            for (int i = 0; i < 0x80; i += 0x20)
                NXLOG_I(kTag, "smooth: animator +0x%02x: %016llx %016llx %016llx %016llx", i, static_cast<unsigned long long>(rd<uint64_t>(animator + i)),
                        static_cast<unsigned long long>(rd<uint64_t>(animator + i + 8)), static_cast<unsigned long long>(rd<uint64_t>(animator + i + 16)),
                        static_cast<unsigned long long>(rd<uint64_t>(animator + i + 24)));
            for (int k = 0; k < 4; ++k) {
                const uint64_t p2 = rd<uint64_t>(animator + 8 * static_cast<uint64_t>(k));
                if (ok(p2, 0x40))
                    NXLOG_I(kTag, "smooth: *(animator+0x%02x)=0x%llx: %016llx %016llx %016llx %016llx %016llx %016llx", 8 * k, static_cast<unsigned long long>(p2),
                            static_cast<unsigned long long>(rd<uint64_t>(p2)), static_cast<unsigned long long>(rd<uint64_t>(p2 + 8)),
                            static_cast<unsigned long long>(rd<uint64_t>(p2 + 16)), static_cast<unsigned long long>(rd<uint64_t>(p2 + 24)),
                            static_cast<unsigned long long>(rd<uint64_t>(p2 + 32)), static_cast<unsigned long long>(rd<uint64_t>(p2 + 40)));
            }
            const uint64_t r0 = guest::call(c, g.base + layout::kAnimIndexOf, animator, static_cast<uint64_t>(id), 0, 0, 0, guest::scratch(c));
            NXLOG_I(kTag, "smooth: index_of(animator, id %d) returned 0x%llx", id, static_cast<unsigned long long>(r0));
        }
        return "anim vector";
    }
    const uint64_t sp = guest::scratch(c);
    const uint64_t r = guest::call(c, g.base + layout::kAnimIndexOf, animator, static_cast<uint64_t>(id), 0, 0, 0, sp);
    uint64_t anim = 0;
    if (static_cast<uint32_t>(r) < count) anim = rd<uint64_t>(arr + 8 * static_cast<uint32_t>(r));
    else
        for (uint64_t i = 0; i < count; ++i)
            if (rd<uint64_t>(arr + 8 * i) == r) anim = r;
    if (!ok(anim, layout::kAnimSpeed + 4)) return "anim object";
    const float s = rd<float>(anim + layout::kAnimStart), e = rd<float>(anim + layout::kAnimEnd), sp_ = rd<float>(anim + layout::kAnimSpeed);
    if (!std::isfinite(s) || !std::isfinite(e) || !std::isfinite(sp_) || std::fabs(e - s) < 0.5f || std::fabs(e - s) > 100000.f) return "anim frames";
    t.anim_start = s;
    t.anim_end = e;
    NXLOG_I(kTag, "smooth: transition anim_id %d idx %llu anim 0x%llx start %.1f end %.1f speed %.2f flags 0x%x frame %.1f (index_of returned 0x%llx)", id,
            static_cast<unsigned long long>(static_cast<uint32_t>(r) < count ? static_cast<uint32_t>(r) : 0), static_cast<unsigned long long>(anim), s, e, sp_,
            rd<uint32_t>(anim + layout::kAnimFlags), rd<float>(anim + layout::kAnimFrame), static_cast<unsigned long long>(r));
    *out = anim;
    return nullptr;
}

// The slide of row n -> n + 1 starts (the d-pad's own steps: the animated first-row set, then the changed callback).
const char* start_transition(::Ctx* c, int n) {
    if (!ok(t.sel, kSelBytes)) return "selector";
    const uint64_t sp = guest::scratch(c);
    guest::call(c, g.base + layout::kSelSetFirst, t.sel, static_cast<uint64_t>(n + 1), 0, 0, 0, sp);
    const int state = sel_i32(layout::kSelScroll), first = sel_i32(layout::kSelFirstRow);
    NXLOG_I(kTag, "smooth: transition n %d state %d first %d", n, state, first);
    if (first != n + 1 || state < 1 || state > 4) return "transition state";
    const uint64_t cb = rd<uint64_t>(t.sel + layout::kSelCallback), owner = rd<uint64_t>(t.sel + layout::kSelOwner);
    if (cb && ok(owner, layout::kListWidgetState + 4)) guest::call(c, cb, owner, rd<uint64_t>(t.sel + layout::kSelArg), 0, 0, 0, sp);
    uint64_t anim = 0;
    if (const char* why = find_anim(c, state, &anim)) return why;
    t.state = state;
    t.anim = anim;
    t.anchored = false;
    t.prev_y_ok = false;
    t.last_frac = -1.f;
    return nullptr;
}

// Sets the transition's animation to the fraction (of its frames) and stops it playing, dirty. False: the animation is not readable.
bool scrub(float frac, uint32_t* flags, float* frame) {
    if (!ok(t.anim, layout::kAnimSpeed + 4)) return false;
    *frame = t.anim_start + frac * (t.anim_end - t.anim_start);
    const uint32_t f = (rd<uint32_t>(t.anim + layout::kAnimFlags) & ~layout::kAnimPlayingBits) | layout::kAnimDirtyBit;
    wr<uint32_t>(t.anim + layout::kAnimFlags, f);
    wr<float>(t.anim + layout::kAnimFrame, *frame);
    *flags = rd<uint32_t>(t.anim + layout::kAnimFlags);
    return true;
}

// ---- the tick ----

void init(const screens::Top& top) {
    Kind kind;
    float pitch;
    uint64_t screen, sel;
    int first_row;
    {
        std::lock_guard<std::mutex> lock(g.m);
        kind = g.kind, pitch = g.pitch, screen = g.screen, sel = g.sel, first_row = g.first_row;
    }
    t = Game{};
    t.session = g.session.load();
    t.kind = kind, t.pitch = pitch, t.screen = screen, t.sel = sel;
    spec_of(kind, &t.spec);
    t.t0 = t.last = Clock::now();
    t.inited = true;
    if (top.screen != screen) return fail("screen");
    if (!ok(sel, kSelBytes)) return fail("selector");
    const int anim_on = rd<uint8_t>(sel + layout::kSelAnimOn);
    t.rows = sel_i32(layout::kSelRows);
    t.cols = sel_i32(layout::kSelColumns);
    t.count = screens::count(sel);
    const int state = sel_i32(layout::kSelScroll);
    int32_t ids[layout::kSelStates];
    for (int i = 0; i < layout::kSelStates; ++i) ids[i] = sel_i32(layout::kSelAnimIds + 4 * static_cast<uint64_t>(i));
    const uint64_t animator = rd<uint64_t>(sel + layout::kSelAnimator), owner = rd<uint64_t>(sel + layout::kSelOwner);
    uint64_t anims = 0;
    if (ok(animator + layout::kAnimVec, 16)) anims = rd<uint64_t>(animator + layout::kAnimVec + 8);
    if (t.rows < 1 || t.rows > 16 || t.cols < 1 || t.cols > 16 || t.count < 1) return fail("rows or count");
    t.max_first = std::max(0, (t.count + t.cols - 1) / t.cols - t.rows);
    NXLOG_I(kTag,
            "smooth: start %s sel 0x%llx screen 0x%llx anim_on %d state %d first %d (game %d) index %d noinput %d rows %d cols %d count %d maxfirst %d pitch %.0f "
            "owner 0x%llx liststate %d animator 0x%llx anims %llu ids [%d %d %d %d %d %d %d %d %d %d %d %d %d]",
            screens::kind_name(kind), static_cast<unsigned long long>(sel), static_cast<unsigned long long>(screen), anim_on, state, sel_i32(layout::kSelFirstRow),
            first_row, sel_i32(layout::kSelIndex), rd<uint8_t>(sel + layout::kSelNoInput), t.rows, t.cols, t.count, t.max_first, pitch,
            static_cast<unsigned long long>(owner), ok(owner, layout::kListWidgetState + 4) ? rd<int32_t>(owner + layout::kListWidgetState) : -1,
            static_cast<unsigned long long>(animator), static_cast<unsigned long long>(anims), ids[0], ids[1], ids[2], ids[3], ids[4], ids[5], ids[6], ids[7],
            ids[8], ids[9], ids[10], ids[11], ids[12]);
    if (!anim_on) return fail("animations off");
    for (int s = 1; s <= 4; ++s)
        if (ids[s] < 0) return fail("no animation for a down transition state");
    if (!ok(owner, layout::kListWidgetState + 4)) return fail("owner");
    set_phase(Phase::Active);
}

void game_frame(::Ctx* c) {
    const screens::Top top = screens::top(g.base, 0);
    const bool armed = g.armed.load(std::memory_order_acquire);
    if (!armed) {
        if (g.cleanup.exchange(false) && t.inited && !t.failed && t.cur_n >= 0 && top.screen == t.screen && ok(t.sel, kSelBytes)) {
            const int s = sel_i32(layout::kSelScroll);
            if (t.trans || s < 9 || s > 12) {   // stopped in a slide: rest on the nearest row
                const int n = std::clamp(static_cast<int>(std::lround(g.f.load())), 0, t.max_first);
                const char* why = rest_at(c, n);
                NXLOG_I(kTag, "smooth: stop (cleanup) %s state %d first %d index %d%s%s", screens::kind_name(t.kind), sel_i32(layout::kSelScroll),
                        sel_i32(layout::kSelFirstRow), sel_i32(layout::kSelIndex), why ? " NOT at rest: " : "", why ? why : "");
            }
        }
        t.trans = false;
        t.inited = false;
        return;
    }
    if (g.session.load() != t.session || !t.inited) {
        init(top);
        if (t.failed) return;
    }
    if (t.failed) return;
    if (top.screen != t.screen) return fail("the top screen changed");
    if (!ok(t.sel, kSelBytes)) return fail("selector");
    const auto now = Clock::now();
    const float dt_ms = std::chrono::duration<float, std::milli>(now - t.last).count();
    t.last = now;

    float F = std::clamp(g.f.load(std::memory_order_relaxed), 0.f, static_cast<float>(t.max_first));
    const bool rest_req = g.rest_req.load(std::memory_order_relaxed);
    int n = static_cast<int>(std::floor(F + kEps));
    float u = F - static_cast<float>(n);
    if (rest_req) n = std::clamp(static_cast<int>(std::lround(F)), 0, t.max_first), u = 0.f;
    if (n >= t.max_first) n = t.max_first, u = 0.f;
    if (u < kEps) u = 0.f;

    uint64_t roots[kMaxRoots];
    int nr;
    {
        std::lock_guard<std::mutex> lock(g.m);
        nr = g.n_roots;
        std::copy(g.roots, g.roots + nr, roots);
    }
    pick_refs(roots, nr);

    // a curve sample: the pose the last tick set, read back from the drawn row now
    Curve& curve = curves[curve_index(t.kind)];
    float ya = -1.f, yb = -1.f, y1;
    const bool ya_ok = pane_y(t.ref_a, &ya, &y1);
    if (!ya_ok) ya = -1.f;
    if (!pane_y(t.ref_b, &yb, &y1)) yb = -1.f;
    if (t.trans && t.last_frac >= 0.f && ya_ok && !curve.ready) {
        if (t.prev_y_ok && std::fabs(ya - t.prev_y) > 1.3f * t.pitch) {
            t.anchored = false;   // the pane jumped (rebound): no sample
        } else if (!t.anchored) {
            if (t.last_frac <= 0.1f || t.last_frac >= 0.9f) t.anchored = true, t.anchor_frac = t.last_frac, t.anchor_y = ya;
        } else {
            const float disp = t.anchor_frac + (t.anchor_y - ya) / t.pitch;
            if (disp > -0.2f && disp < 1.2f) curve.add(t.last_frac, std::clamp(disp, 0.f, 1.f));
        }
        t.prev_y = ya, t.prev_y_ok = true;
    }

    const auto rest = [&](int row) -> bool {
        const char* why = rest_at(c, row);
        if (why && !std::strcmp(why, "no input")) {
            if (++t.blocked > kMaxBlocked) fail("the list takes no input");
            return false;
        }
        if (why) {
            fail(why);
            return false;
        }
        t.blocked = 0;
        return true;
    };
    if (t.cur_n != n) {   // a) a new row
        if (!rest(n)) return;
        t.cur_n = n;
        t.trans = false;
    }
    float frac = -1.f, frame = 0.f;
    uint32_t flags = 0;
    if (u > 0.f) {   // b) the slide of n -> n + 1 at u
        if (!t.trans) {
            if (const char* why = start_transition(c, n)) return fail(why);
            t.trans = true;
        }
        frac = std::clamp(curve.inverse(u), 0.f, 1.f);
        if (!scrub(frac, &flags, &frame)) return fail("anim write");
        t.last_frac = frac;
    } else if (t.trans) {   // c) back on row n
        if (!rest(n)) return;
        t.trans = false;
    }
    if (rest_req && !t.trans && t.cur_n == n) set_phase(Phase::Rest);
    else set_phase(Phase::Active);
    if (!curve.ready && curve.build())
        NXLOG_I(kTag, "smooth: curve learned (%d of %d bins) %s: u->frame fraction 0.25 %.3f 0.5 %.3f 0.75 %.3f", curve.n - 2, kBins - 1,
                screens::kind_name(t.kind), curve.inverse(0.25f), curve.inverse(0.5f), curve.inverse(0.75f));
    if (t.lines < kMaxLogLines) {
        ++t.lines;
        const uint64_t owner = rd<uint64_t>(t.sel + layout::kSelOwner);
        NXLOG_D(kTag, "smooth: t %lld F %.3f n %d u %.3f state %d frac %.3f frame %.2f flags 0x%x ya %.1f yb %.1f fy %.1f dt %.1f liststate %d noinput %d",
                static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(now - t.t0).count()), F, n, u, sel_i32(layout::kSelScroll), frac,
                frame, flags, ya, yb, g.finger_y.load(std::memory_order_relaxed), dt_ms,
                ok(owner, layout::kListWidgetState + 4) ? rd<int32_t>(owner + layout::kListWidgetState) : -1, rd<uint8_t>(t.sel + layout::kSelNoInput));
    }
}

// Main thread, every frame: the row root panes from the kept picture.
void frame(bool, double, play::GameFrame*) {
    if (g.armed.load(std::memory_order_relaxed) && menu_picture::age_ms() >= 0) {
        Spec sp;
        Kind kind;
        {
            std::lock_guard<std::mutex> lock(g.m);
            kind = g.kind;
        }
        if (spec_of(kind, &sp)) {
            const menu_picture::Picture& pic = menu_picture::picture();
            uint64_t roots[kMaxRoots];
            int nr = 0;
            for (const Pane& p : pic.panes) {
                if (p.lay_id != sp.lay || nr >= kMaxRoots) continue;
                if (sp.by_head ? menu_picture::head_is(p.name, layout::kHeadChallengeCard) : name_hash(p.name) == sp.name) roots[nr++] = p.ptr;
            }
            if (nr) {
                std::lock_guard<std::mutex> lock(g.m);
                g.n_roots = nr;
                std::copy(roots, roots + nr, g.roots);
            }
        }
    }
}

void install(const FeatureInstall& in) {
    g.base = in.base;
    g.armed.store(false);
}

void remove() { g.armed.store(false); }

}  // namespace

bool begin(Kind kind, uint64_t screen, uint64_t sel, float pitch, int first_row, float f) {
    Spec s;
    if (!spec_of(kind, &s) || !sel || !screen || !(pitch > 1.f)) return false;
    {
        std::lock_guard<std::mutex> lock(g.m);
        const bool same = g.armed.load() && g.sel == sel && g.screen == screen && g.phase.load() == static_cast<int>(Phase::Active);
        g.kind = kind, g.screen = screen, g.sel = sel, g.pitch = pitch, g.first_row = first_row;
        g.f.store(f, std::memory_order_relaxed);
        g.rest_req.store(false);
        if (same) return true;   // a new finger on the list that is still moving: its state stays
        g.n_roots = 0;
    }
    set_phase(Phase::Pending);
    g.session.fetch_add(1);
    g.armed.store(true, std::memory_order_release);
    return true;
}

void set_target(float f, float finger_y) {
    g.f.store(f, std::memory_order_relaxed);
    g.finger_y.store(finger_y, std::memory_order_relaxed);
}

void request_rest() { g.rest_req.store(true, std::memory_order_relaxed); }

Phase phase() { return g.armed.load(std::memory_order_acquire) ? static_cast<Phase>(g.phase.load(std::memory_order_acquire)) : Phase::Idle; }

void end(const char* why) {
    if (!g.armed.exchange(false)) return;
    g.rest_req.store(false);
    g.cleanup.store(true);
    NXLOG_I(kTag, "smooth: stop (%s) %s F %.3f", why, screens::kind_name(g.kind), g.f.load());
    set_phase(Phase::Idle);
}

const Feature kSmoothScrollFeature = {.name = "smooth_scroll", .install = &install, .remove = &remove, .frame = &frame, .game_frame = &game_frame};

}  // namespace nxrt::games::pkp::smooth_scroll
