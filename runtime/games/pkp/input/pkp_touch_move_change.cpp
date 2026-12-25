// SPDX-License-Identifier: GPL-3.0-or-later
// Game layer, touch mode 2: the game's own move change run for the Move control (pkp_touch_move_change.h). Three paths, chosen per change
// (the wheel showing, changing and hiding for every change is a "dance"):
//   direct  the game's own "switch moves" press (D-left / D-right, actions 142 / 143, effective()) held kDirectNs: no wheel at all. Only
//           when the handy bag (the HUD pouch) is not set to always display: with it shown the same presses step the pouch (5150/349
//           vs 5150/109). Read as: a current picture with no pouch drawn for kPouchGoneNs (the setting's byte is not needed; a setting
//           toggled mid-game is followed within kPouchGoneNs). Desk run: pouch hidden, one D-right = the next move, no screen;
//           pouch shown, D-right changes no move. If the HUD still shows the old move after kSettleNs (the setting on with no pouch
//           drawn, a single move), the change runs again by the wheel (guards below).
//   fast    the pouch shown, and the wheel seen before (its learned slots and each slot's icon cached from the last open; they change only
//           when the player registers moves): the target slot is known before L goes down, so L is held, the d-pad direction of the target
//           added as soon as the wheel screen is on the stack (class kClsWheel, about 40 ms) and held until the wheel has animated in (its
//           panes in the picture, which also re-aim the pick if the moves on it changed) plus kFastHoldNs, L alone kFastCloseNs, let go: the
//           wheel on the stack about 0.45 s instead of 0.95 (the game takes no pick earlier: see kFastHoldNs). After it the HUD must show
//           the target's icon within kSettleNs, else the cache is dropped (and the retry rule below applies).
//   slow    the wheel not seen yet, or the HUD's move in no cached slot (what the game does for L held + a d-pad direction + L released,
//           run): L down; the wheel opens (its panes in the kept picture, which also say which slots hold a move, cached); the
//           d-pad direction of the next (dir 1) or previous (-1) learned slot, clockwise from the top, held kPickNs; then L alone for
//           kCloseNs and let go. The wheel's open highlights nothing: the current slot is the one whose icon sprite (its UV record) equals
//           the HUD's, read when the change starts; when none matches, the slot tracked from the last change (g_cur, the top slot at the
//           start) is used and logged as unknown.
// Guards: a single learned move (cached mask with one slot) changes nothing and opens nothing for kSingleNs, then the wheel is looked at
// again (a second move may have been learned, or another save loaded); the wheel still on the stack kStuckNs after
// L was let go (the game's wheel option set to toggle, where letting go of L does not close it) gets one B. A
// change asked while one runs is queued (one; a further one is logged and dropped) and starts when the running one settled: the next
// change reads the HUD's move, which must show the last change first. Any screen on top that is not the wheel (the player opened the
// Bag mid-change, a talk, a load) ends the change and drops the queue at once: L must never reach a menu. A change the HUD
// does not confirm within kSettleNs runs once more by the slow wheel only when the HUD was read and still shows the old move; an
// unreadable HUD ends it unconfirmed (a retry could change the move twice). Every step is logged ("own: move -> ...").
#include "input/pkp_touch_move_change.h"
#include "core/pkp_guest.h"
#include "core/pkp_layout.h"
#include "input/pkp_touch_controls.h"
#include "ui/pkp_menu_picture.h"
#include "ui/pkp_screens.h"
#include "ui/pkp_touch_map.h"

#include <cmath>
#include <cstdio>
#include <cstring>

#include "nxrt/frame_limiter.h"
#include "nxrt/log.h"

namespace nxrt::games::pkp::touch_move_change {
namespace {

using touch_controls::effective;

constexpr uint64_t kMs = 1'000'000;
constexpr uint64_t kOpenTimeoutNs = 2000 * kMs, kPickNs = 250 * kMs, kCloseNs = 200 * kMs;              // slow
constexpr uint64_t kFastOpenTimeoutNs = 1000 * kMs;
// fast: the d-pad held from the wheel's open until its panes are in a current picture plus kFastHoldNs (at most kFastPickMaxNs), then L
// alone kFastCloseNs. Desk runs (60 fps): the wheel takes the d-pad only once it has animated in, about 250 ms after it is on
// the stack (when its panes reach the kept picture): a d-pad let go at 250 ms changed nothing in 2 of 3 tries, held to 300 or 350 ms it
// changed the move 6 of 6; the screen leaves the stack about 150 ms after L is let go.
constexpr uint64_t kFastHoldNs = 50 * kMs, kFastPickMaxNs = 500 * kMs, kFastCloseNs = 50 * kMs;
constexpr uint64_t kDirectNs = 100 * kMs;      // direct: the press (2 game frames at 20 fps)
constexpr uint64_t kPouchGoneNs = 500 * kMs;   // the pouch not drawn this long (a picture is kept at least every 150 ms): not always displayed
constexpr uint64_t kSettleNs = 1000 * kMs;     // after the last bit: the HUD shows the new move within this
constexpr uint64_t kStuckNs = 600 * kMs, kBackNs = 100 * kMs;   // the wheel still up this long after L was let go: B held this long
constexpr uint16_t kActionPrevMove = 142, kActionNextMove = 143;   // D-left / D-right "switch moves" (CONTROLS-map, 5150/109)
constexpr uint64_t kSingleNs = 10'000 * kMs;   // a wheel seen with one move is taken as that for this long
constexpr int kSlots = 8;
constexpr float kWheelReach = 300.f;   // canvas px: a skill icon this near the ring's centre is a wheel slot's (the HUD's is far off)
constexpr float kHudIconReach = 200.f; // canvas px: the HUD icon is the one this near the move HUD's centre
constexpr size_t kUvBytes = 32;

enum class Phase : uint8_t { Idle, Direct, Open, Pick, Close, FastOpen, FastPick, FastClose, Settle };
enum class Path : uint8_t { Direct, Slow, Fast };
const char* path_name(Path p) { return p == Path::Direct ? "direct" : p == Path::Fast ? "fast wheel" : "wheel"; }
struct Wheel {
    Phase ph = Phase::Idle;
    Path path = Path::Slow;
    uint64_t t = 0, t0 = 0, open_ns = 0, ready_ns = 0, back_until = 0;   // phase, change start; fast: the wheel on the stack, in the picture; B until
    int dir = 0, from = -1, to = 0;
    bool have_hud = false, back_sent = false, retried = false;   // retried: the one retry by the slow wheel was used
    float hud_uv[8] = {};                  // the HUD's move icon when the change started
};
struct Cache { bool ok = false; uint64_t seen = 0; unsigned mask = 0; float uv[kSlots][8] = {}; };   // the wheel at its last open
Wheel g_wheel;
Cache g_cache;
int g_cur = 0;                           // the tracked current slot of the wheel (ring position, 0 top)
int g_queued = 0;                        // a change asked while one ran (-1 / 1), 0 none
uint64_t g_pouch_ns = 0;                 // the HUD pouch last drawn (pouch_seen, start)

uint64_t bit(play::Act a) { return a == play::Act::None ? 0 : 1ull << static_cast<int>(a); }
double ms(uint64_t ns) { return static_cast<double>(ns) / 1e6; }

// A picture pane's sprite UV record (8 floats) into out; false when the pane has none.
bool icon_uv(const menu_picture::Pane& p, float out[8]) {
    if (p.lay_id != layout::kLaySkillIcon || !guest::ok(p.ptr + layout::kPaneKind, 1)) return false;
    const uint8_t kind = guest::rd<uint8_t>(p.ptr + layout::kPaneKind);
    if (kind != 1 && kind != 3) return false;
    const uint64_t rec = guest::ok(p.ptr + layout::kPaneTexture, 8) ? guest::rd<uint64_t>(p.ptr + layout::kPaneTexture) : 0;
    if (!rec || !guest::ok(rec + layout::kTextureUv, kUvBytes)) return false;
    std::memcpy(out, reinterpret_cast<const void*>(rec + layout::kTextureUv), kUvBytes);
    return true;
}
// The current move's icon in the world HUD (the icon pane nearest the move HUD's centre button); false when not found.
bool hud_icon_uv(float out[8]) {
    float r[4];
    if (!touch_map::world_rect(touch_map::WorldPart::MoveHud, r)) return false;
    const float cx = (r[0] + r[2]) * 0.5f, cy = (r[1] + r[3]) * 0.5f;
    float best = kHudIconReach;
    bool found = false;
    for (const auto& p : menu_picture::picture().panes) {
        float uv[8];
        const float d = std::hypot(p.cx() - cx, p.cy() - cy);
        if (d < best && icon_uv(p, uv)) best = d, found = true, std::memcpy(out, uv, kUvBytes);
    }
    return found;
}
// The wheel in the kept picture: the learned slots as a bit mask over the 8 ring positions (0 when the wheel is not in a current picture),
// the slot whose icon equals the HUD's one (-1 for none) and each learned slot's icon (uvs).
unsigned wheel_slots(const Wheel& w, int* current, float uvs[kSlots][8]) {
    *current = -1;
    const int age = menu_picture::age_ms();
    if (age < 0 || age > touch_map::kPictureMaxMs) return 0;
    const auto& panes = menu_picture::picture().panes;
    float cxs[2 * kSlots], cys[2 * kSlots];   // the slots' centres (two item panes sit on each, one is kept)
    int n = 0;
    for (const auto& p : panes) {
        if (p.lay_id != layout::kLayMoveWheel || !p.item) continue;
        bool dup = false;
        for (int i = 0; i < n; ++i) dup |= std::fabs(cxs[i] - p.cx()) < 4.f && std::fabs(cys[i] - p.cy()) < 4.f;
        if (!dup && n < 2 * kSlots) cxs[n] = p.cx(), cys[n] = p.cy(), ++n;
    }
    if (n != kSlots) return 0;
    float sx = 0, sy = 0;
    for (int i = 0; i < n; ++i) sx += cxs[i], sy += cys[i];
    sx /= static_cast<float>(n), sy /= static_cast<float>(n);   // the ring's centre
    unsigned mask = 0;
    for (const auto& p : panes) {
        float uv[8];
        if (std::hypot(p.cx() - sx, p.cy() - sy) > kWheelReach || !icon_uv(p, uv)) continue;   // a learned slot: a picture pane with a sprite
        const float deg = std::atan2(p.cx() - sx, sy - p.cy()) * 57.29578f;   // clockwise from the top
        const int k = (static_cast<int>(std::lround(deg / 45.f)) % kSlots + kSlots) % kSlots;
        mask |= 1u << k;
        std::memcpy(uvs[k], uv, kUvBytes);
        if (w.have_hud && std::memcmp(uv, w.hud_uv, kUvBytes) == 0) *current = k;
    }
    return mask;
}
// The d-pad bits (Act) that point at ring slot k (0 top, clockwise).
uint64_t slot_bits(int k) {
    using A = play::Act;
    static constexpr A up[kSlots] = {A::DpadUp, A::DpadUp, A::None, A::DpadDown, A::DpadDown, A::DpadDown, A::None, A::DpadUp};
    static constexpr A side[kSlots] = {A::None, A::DpadRight, A::DpadRight, A::DpadRight, A::None, A::DpadLeft, A::DpadLeft, A::DpadLeft};
    return bit(up[k]) | bit(side[k]);
}
// The next learned slot from cur in direction dir (cur itself when it is the only one).
int next_slot(unsigned mask, int cur, int dir) {
    for (int k = 1; k <= kSlots; ++k) {
        const int s = ((cur + dir * k) % kSlots + kSlots) % kSlots;
        if (mask >> s & 1u) return s;
    }
    return cur;
}
bool wheel_up() {
    const screens::Top t = touch_map::snapshot().top;
    return t.kind == screens::Kind::Other && t.cls == layout::kClsWheel;
}

// A change starts: the path (file comment) and its first phase.
void begin(int dir, uint64_t now) {
    Wheel w;
    w.dir = dir, w.t = w.t0 = now;
    w.have_hud = hud_icon_uv(w.hud_uv);
    const char* way = dir < 0 ? "previous" : "next";
    if (g_cache.ok && __builtin_popcount(g_cache.mask) < 2 && now - g_cache.seen > kSingleNs) g_cache.ok = false;
    if (g_cache.ok && __builtin_popcount(g_cache.mask) < 2) {
        NXLOG_I("touch", "own: move -> %s: one move learned (mask 0x%02x): nothing", way, g_cache.mask);
        return;
    }
    float pr[4];
    const int age = menu_picture::age_ms();
    const bool pouch = touch_map::world_rect(touch_map::WorldPart::Pouch, pr);
    if (pouch) g_pouch_ns = now;
    if (age >= 0 && age <= touch_map::kPictureMaxMs && !pouch && now - g_pouch_ns >= kPouchGoneNs) {
        w.path = Path::Direct, w.ph = Phase::Direct;
        g_wheel = w;
        NXLOG_I("touch", "own: move -> direct %s: %s held %.0f ms (the HUD pouch not drawn for %.0f ms)", way,
                play::act_info(effective(dir < 0 ? kActionPrevMove : kActionNextMove)).name, ms(kDirectNs), g_pouch_ns ? ms(now - g_pouch_ns) : -1.);
        return;
    }
    int cur = -1;
    for (int k = 0; g_cache.ok && w.have_hud && k < kSlots; ++k)
        if ((g_cache.mask >> k & 1u) && std::memcmp(g_cache.uv[k], w.hud_uv, kUvBytes) == 0) cur = k;
    if (cur >= 0) {
        w.path = Path::Fast, w.ph = Phase::FastOpen, w.from = cur, w.to = next_slot(g_cache.mask, cur, dir);
        g_wheel = w;
        NXLOG_I("touch", "own: move -> fast wheel %s: slot %d -> %d (%d moves, mask 0x%02x), L down (%s)", way, cur, w.to,
                __builtin_popcount(g_cache.mask), g_cache.mask, play::act_info(effective(layout::kActionChangeMoves)).name);
        return;
    }
    w.path = Path::Slow, w.ph = Phase::Open;
    g_wheel = w;
    NXLOG_I("touch", "own: move -> wheel L down (%s; %s)", play::act_info(effective(layout::kActionChangeMoves)).name,
            !g_cache.ok ? "no wheel cached yet" : !w.have_hud ? "the HUD's move not read" : "the HUD's move in no cached slot");
}

// The last bit is out: the settle phase checks the HUD (and the wheel closing).
void settle(Wheel& w, uint64_t now) {
    w.ph = Phase::Settle;
    w.t = now;
}

}  // namespace

void start(int dir, uint64_t now) {
    if (g_wheel.ph != Phase::Idle) {   // one change at a time; one more waits
        if (!g_queued) {
            g_queued = dir;
            NXLOG_I("touch", "own: move -> change %s queued: one is running (%s, phase %d, %.0f ms in)", dir < 0 ? "previous" : "next",
                    path_name(g_wheel.path), static_cast<int>(g_wheel.ph), ms(now - g_wheel.t0));
        } else {
            NXLOG_I("touch", "own: move -> change %s ignored: one is running and one is queued", dir < 0 ? "previous" : "next");
        }
        return;
    }
    begin(dir, now);
}

void pouch_seen(uint64_t now) { g_pouch_ns = now; }

uint64_t step(uint64_t now) {
    Wheel& w = g_wheel;
    if (w.ph != Phase::Idle || g_queued) {   // a screen that is not the wheel (Bag, Menu, a talk, a load's own screen) ends the change
        const screens::Top t = touch_map::snapshot().top;
        if (t.kind != screens::Kind::None && !(t.kind == screens::Kind::Other && t.cls == layout::kClsWheel)) {
            char why[48];
            std::snprintf(why, sizeof why, "the screen %s cls 0x%x opened", screens::kind_name(t.kind), static_cast<unsigned>(t.cls));
            stop(why);
            return 0;
        }
    }
    if (w.ph == Phase::Idle && g_queued) {
        const int d = g_queued;
        g_queued = 0;
        begin(d, now);
    }
    const uint64_t l = bit(effective(layout::kActionChangeMoves));
    using P = Phase;
    switch (w.ph) {
        case P::Idle: return 0;
        case P::Direct:
            if (now - w.t < kDirectNs) return bit(effective(w.dir < 0 ? kActionPrevMove : kActionNextMove));
            settle(w, now);
            return 0;
        case P::Open: {
            int match;
            float uvs[kSlots][8] = {};
            const unsigned mask = wheel_slots(w, &match, uvs);
            if (!mask) {
                if (now - w.t > kOpenTimeoutNs) {
                    NXLOG_W("touch", "own: move -> the wheel did not open, L let go");
                    w = {};
                    return 0;
                }
                return l;
            }
            g_cache.ok = true, g_cache.seen = now, g_cache.mask = mask;
            std::memcpy(g_cache.uv, uvs, sizeof uvs);
            int cur = match >= 0 ? match : g_cur;
            if (match < 0) NXLOG_I("touch", "own: move -> wheel: current slot unknown, tracked (%d)", cur);
            if (!(mask >> cur & 1u)) cur = static_cast<int>(__builtin_ctz(mask));
            const int to = next_slot(mask, cur, w.dir);
            NXLOG_I("touch", "own: move -> wheel slot %d -> %d (%d moves, mask 0x%02x; cached), open after %.0f ms", cur, to,
                    __builtin_popcount(mask), mask, ms(now - w.t0));
            w.from = cur, w.to = to, w.t = now;
            w.ph = to == cur ? P::Close : P::Pick;
            return l | (to == cur ? 0 : slot_bits(to));
        }
        case P::Pick:
            if (now - w.t < kPickNs) return l | slot_bits(w.to);
            w.t = now;
            w.ph = P::Close;
            return l;
        case P::Close:
            if (now - w.t < kCloseNs) return l;
            g_cur = w.to;
            NXLOG_I("touch", "own: move -> wheel L up, slot %d", w.to);
            settle(w, now);
            return 0;
        case P::FastOpen:
            if (wheel_up()) {
                w.open_ns = w.t = now;
                w.ph = P::FastPick;
                NXLOG_I("touch", "own: move -> fast wheel: the wheel up after %.0f ms, slot %d picked", ms(now - w.t0), w.to);
                return l | slot_bits(w.to);
            }
            if (now - w.t > kFastOpenTimeoutNs) {
                NXLOG_W("touch", "own: move -> fast wheel: the wheel did not open in %.0f ms, L let go", ms(now - w.t0));
                w = {};
                return 0;
            }
            return l;
        case P::FastPick: {
            int match;
            float uvs[kSlots][8] = {};
            if (const unsigned mask = w.ready_ns ? 0 : wheel_slots(w, &match, uvs)) {   // the wheel animated in: it takes the d-pad now
                w.ready_ns = now;
                if (mask != g_cache.mask || std::memcmp(uvs, g_cache.uv, sizeof uvs) != 0) {   // the moves on the wheel changed: aim again
                    g_cache.mask = mask;
                    std::memcpy(g_cache.uv, uvs, sizeof uvs);
                    const int cur = match >= 0 ? match : w.from;
                    const int to = next_slot(mask, cur, w.dir);
                    NXLOG_I("touch", "own: move -> fast wheel: the wheel's moves changed (mask 0x%02x): slot %d -> %d", mask, cur, to);
                    w.from = cur, w.to = to;
                }
            }
            if ((!w.ready_ns || now - w.ready_ns < kFastHoldNs) && now - w.open_ns < kFastPickMaxNs) return l | slot_bits(w.to);
            NXLOG_I("touch", "own: move -> fast wheel: d-pad let go %.0f ms after the open (%s)", ms(now - w.open_ns),
                    w.ready_ns ? "the wheel was in the picture" : "the wheel not seen: the longest hold");
            w.t = now;
            w.ph = P::FastClose;
            return l;
        }
        case P::FastClose:
            if (now - w.t < kFastCloseNs) return l;
            g_cur = w.to;
            NXLOG_I("touch", "own: move -> fast wheel L up, slot %d (%.0f ms after the change started)", w.to, ms(now - w.t0));
            settle(w, now);
            return 0;
        case P::Settle: {
            const bool up = wheel_up();
            if (up && !w.back_sent && now - w.t >= kStuckNs) {
                w.back_sent = true, w.back_until = now + kBackNs;
                NXLOG_W("touch", "own: move -> the wheel is still up %.0f ms after L was let go (wheel set to toggle?): B",
                        ms(now - w.t));
            }
            if (now < w.back_until) return bit(play::Act::BtnB);
            float uv[8];
            const bool hud = hud_icon_uv(uv);
            const bool done = w.path == Path::Direct ? !w.have_hud || (hud && std::memcmp(uv, w.hud_uv, kUvBytes) != 0)   // unread: not checked
                              : w.from == w.to   ? true
                                                 : hud && g_cache.ok && std::memcmp(uv, g_cache.uv[w.to], kUvBytes) == 0;
            if (!up && done) {
                NXLOG_I("touch", "own: move -> done by the %s in %.0f ms (wheel on the stack %s)", path_name(w.path), ms(now - w.t0),
                        w.path == Path::Direct ? "never" : w.path == Path::Fast ? "from its open to L up" : "from its open");
                w = {};
                return 0;
            }
            if (now - w.t < kSettleNs) return 0;
            // Retry once by the slow wheel only when the HUD was read and still shows the old move (the change surely did not happen); an
            // unreadable HUD (under a screen, a load, a stale picture) ends it: a retry then could change the move twice
            const bool old = w.have_hud && hud && std::memcmp(uv, w.hud_uv, kUvBytes) == 0;
            if (w.path != Path::Direct) g_cache.ok = false;
            if (old && !w.retried && !up) {
                NXLOG_W("touch", "own: move -> the %s %s changed nothing in %.0f ms (the HUD still shows the old move): once more by the wheel",
                        path_name(w.path), w.dir < 0 ? "previous" : "next", ms(now - w.t));
                if (w.path == Path::Direct) g_pouch_ns = now;   // the next change too waits for the pouch to be gone a while
                w.path = Path::Slow, w.ph = P::Open, w.t = now, w.retried = true;
                return l;
            }
            NXLOG_W("touch", "own: move -> the %s ended unconfirmed (HUD read %d, old move %d, wheel up %d, retried %d)%s: no retry",
                    path_name(w.path), hud, old, up, w.retried, w.path != Path::Direct ? ", wheel cache dropped" : "");
            w = {};
            return 0;
        }
    }
    return 0;
}

void stop(const char* why) {
    if (g_wheel.ph != Phase::Idle || g_queued)
        NXLOG_I("touch", "own: move -> the %s stopped (%s; phase %d, %.0f ms in, %d queued)", path_name(g_wheel.path), why,
                static_cast<int>(g_wheel.ph), g_wheel.ph != Phase::Idle ? ms(FrameLimiter::now_ns() - g_wheel.t0) : 0., g_queued ? 1 : 0);
    g_wheel = {};
    g_queued = 0;
}

bool running() { return g_wheel.ph != Phase::Idle || g_queued; }

}  // namespace nxrt::games::pkp::touch_move_change
