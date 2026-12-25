// SPDX-License-Identifier: GPL-3.0-or-later
// Touch input, the world finger in touch mode Full (pkp_touch_world.h). Distances in mm through touch_controls::mm_per_height.
// One world finger at a time (the stick is input/pkp_touch_move.h). Landing outside the interaction cross (touch_map::world_rect Bubble,
// or its rectangle last seen within kCrossKeepNs) it sets the aim's pointer from its ray at once (aim::set_pointer, that ray kept while
// Pending) and is Pending until the aim answers (aim::pointer_target):
//   the ray's first solid cell is in reach    still Pending. Moved kSlopMm first: the camera (a phone run: a drag that moves
//                                              at once turns the view even from a block). Still kAimHoldNs: Marker: the pointer follows the
//                                              finger (the game's target highlight moves with it). Lifted: one press of the move (the
//                                              game's button for use move, touch_controls::effective(1)), the pointer kept kAimKeepNs
//                                              for the action's start. Still kContinuousNs: Continuous, the move held until the lift,
//                                              the pointer following. Slid to where the aim has no cell in reach for kTargetWaitNs:
//                                              Cancelled, nothing more until the lift
//   no answer by kTargetWaitNs                a plain finger (the pointer cleared), as is one landing on the cross or whose ray passes
//                                              through a creature's body before (or just past) the aim's cell (the game-frame tick reads
//                                              the characters near the player, core/pkp_resident_census.h positions: a resident or object
//                                              within reach must take A, not a move on the block under it), and every world finger where
//                                              the aim does not aim (camera_aim off, indoors, while an ability action runs)
// A Pending or plain finger:
//   lifted within kTapFullNs and kSlopMm   a tap (not when down for less than kMinTapNs by its own times: a phantom contact): on a block
//                                          in reach: one press of the move aimed at that cell (the landing ray's answer); on the cross or
//                                          a creature: the game's button for A (effective(6)), unless A is on a prompt
//                                          (touch_map::a_on_prompt: an in-hand item's actions are tapped themselves); anywhere else nothing
//                                          (a phone run: a tap on plain ground pressed the current prompt). A tap lifted before the
//                                          aim answered its ray (a 40 ms tap at 20 fps) waits up to kTargetWaitNs for the answer
//   moved kSlopMm                          the camera (input/pkp_touch_move.h camera_drag; the pointer cleared)
// Logs: "world touch: tap ...", "world touch: tap on nothing ...", "world touch: marker at cell x,y,z", "world touch: creature in the
// way, tap ...", "world touch: continuous -> <btn>", "world touch: marker cancelled (out of reach)"; the aim module logs the cell an
// action starts aimed at while the finger aims.
#include "input/pkp_touch_world.h"
#include "core/pkp_guest.h"
#include "core/pkp_layout.h"
#include "core/pkp_resident_census.h"
#include "input/pkp_aim.h"
#include "input/pkp_touch_controls.h"
#include "input/pkp_touch_mode.h"
#include "input/pkp_touch_move.h"
#include "render/pkp_view_projection.h"
#include "ui/pkp_menu_picture.h"
#include "ui/pkp_touch_map.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <mutex>

#include "nxrt/log.h"

namespace nxrt::games::pkp::touch_world {
namespace {

using play::Act;

constexpr const char* kTag = "touch";
constexpr uint64_t kTargetWaitNs = 100 * kMs;   // the aim's answer for a landing finger's ray (a target query runs every game frame)
constexpr uint64_t kContinuousNs = 400 * kMs;   // a marker still this long holds the move
constexpr uint64_t kAimHoldNs = 150 * kMs;      // a finger on a block in reach still this long aims the move; one that moves first is the camera
constexpr uint64_t kCrossKeepNs = 300 * kMs;    // the cross leaves the pane picture for moments while its resident moves: kept this long
// A creature's body for the finger's ray (world units, the cell is 100): an upright cylinder on its CharacterStatus position. Measured on
// a desk run (camera distance 575): taps on the head and body of a resident sleeping on its flower bed by the save's house
// passed 94 and 97 units from its position (y 3200: the probe's "x creatures" projects it to the bottom of the drawn body); a tap on
// the sand two cells in front of it passed 233 units off. Its body is drawn about 1.2 cells wide and tall.
constexpr float kBodyRadius = 110.f, kBodyHeight = 200.f;
// A resident's flower bed is solid for the aim's ray but drawn low: a finger on a resident sleeping two cells past the bed's first solid
// cell (the creature at x cell 942, the cell 940,32,938) sees the resident, so a body up to this far past the cell counts
constexpr float kBodyPast = 250.f;
constexpr size_t kMaxCreatures = 32;   // characters taken near the player (a crowd past this is cut)
constexpr float kNearCreatures = 600.f;   // world units around the player: the camera sits about 575 behind, the aim reaches 2 cells
constexpr float kSelf = 30.f;             // a record this close to the local player's position is its own
// With no aim cell (the sky, out of reach, the stick zone) a body counts only this near the player and before the ray's crossing of the
// player's ground plane (plus kBodyPast): a resident behind the house wall, 510 units off, took a tap as A (a desk test)
constexpr float kNearNoCell = 400.f;
constexpr uint64_t kAimKeepNs = 150 * kMs;   // the finger's aim outlives a hold by this (the action's start reads it)
constexpr uint64_t kMinTapNs = touch_map::kMinTapNs;

struct State {
    play::GameHost* host = nullptr;
    float cross[4] = {};                   // the interaction cross's rectangle (canvas px) when last seen, at cross_ns
    uint64_t cross_ns = 0;                 // 0: not seen
    uint64_t aim_until = 0;                // the finger's aim is cleared after aim_until (0: not set)
    std::mutex view_m;
    view_projection::View view;            // captured by the game-frame tick
    float creatures[kMaxCreatures][3] = {};   // the characters' positions near the player, read by the game-frame tick (under view_m)
    size_t n_creatures = 0;
    float self[3] = {};                    // the local player's position at that read (under view_m)
    Track lifted;                          // a tap lifted before the aim answered its ray (world_finger), decided by lifted_until
    uint64_t lifted_held = 0, lifted_until = 0;   // its contact time; 0: none waiting
};
State g;

bool finger_ray(float u, float v, float o[3], float d[3]) {
    view_projection::View vw;
    {
        std::lock_guard<std::mutex> lock(g.view_m);
        vw = g.view;
    }
    return view_projection::picture_ray(vw, u, v, o, d);
}

}  // namespace

// The aim's pointer on the finger's ray (aim::set_pointer); kept kAimKeepNs past the last frame that sets it.
bool aim_at(const Track& t, uint64_t now, Out& o) {
    float org[3], dir[3];
    if (!finger_ray(t.u, t.v, org, dir)) return false;
    aim::set_pointer(org, dir);
    g.aim_until = now + kAimKeepNs;
    o.aiming = true;
    return true;
}

namespace {

// The aim's answer for a Pending finger's ray: a cell in reach (target, or a creature in front of it: a_tap). False: no answer yet.
bool take_answer(Track& t) {
    int cell[3];
    float body[3];
    if (!aim::pointer_target(cell)) return false;
    if (creature_in_way(t.u, t.v, cell, body)) t.plain = t.a_tap = true;
    else t.target = true, std::copy(cell, cell + 3, t.cell);
    return true;
}

// A Pending finger lifted (the file comment's tap rules): the move on a block in reach, A on the cross or a creature, else nothing.
// keep: the pointer belongs to a newer world finger (a lifted tap decided late, settle_lifted), so it is not cleared here.
void tap_lift(const Track& t, uint64_t held, bool still, bool keep = false) {
    float body[3];
    const auto drop = [keep] {
        if (!keep) clear_aim();
    };
    if (held > kTapFullNs || !still) {
        drop();
    } else if (held < kMinTapNs) {
        drop();
        NXLOG_D(kTag, "world touch: tap at %.3f,%.3f -> nothing (down %.1f ms, under %llu ms)", t.u, t.v, static_cast<double>(held) / kMs,
                static_cast<unsigned long long>(kMinTapNs / kMs));
    } else if (t.target && !t.plain) {   // the pointer (this finger's ray) is kept kAimKeepNs for the action's start
        const Act a = touch_controls::effective(1);
        g.host->pulse(a);
        NXLOG_D(kTag, "world touch: tap at %.3f,%.3f on cell %d,%d,%d (down %.0f ms) -> %s", t.u, t.v, t.cell[0], t.cell[1], t.cell[2],
                static_cast<double>(held) / kMs, play::act_info(a).name);
    } else if (drop(), !t.a_tap && !creature_in_way(t.u, t.v, nullptr, body)) {
        NXLOG_D(kTag, "world touch: tap on nothing at %.3f,%.3f (down %.0f ms)", t.u, t.v, static_cast<double>(held) / kMs);
    } else if (touch_map::a_on_prompt()) {
        NXLOG_D(kTag, "world touch: tap at %.3f,%.3f (down %.0f ms) -> nothing (A is on a prompt, or no current picture)", t.u, t.v,
                static_cast<double>(held) / kMs);
    } else {
        const Act a = touch_controls::effective(6);
        g.host->pulse(a);
        char on[64] = "";   // a tap A for a creature found at the lift (not the cross, not the landing's creature test) says where
        if (!t.a_tap) std::snprintf(on, sizeof on, " (a creature at %.0f,%.0f,%.0f)", body[0], body[1], body[2]);
        NXLOG_D(kTag, "world touch: tap at %.3f,%.3f (down %.0f ms) -> %s%s", t.u, t.v, static_cast<double>(held) / kMs,
                a == Act::BtnA ? "A" : play::act_info(a).name, on);
    }
}

}  // namespace

const char* side_name(Side s) {
    static const char* const kNames[] = {"menu", "stick", "world", "none", "edge", "grown", "photo", "own", "pinch"};
    return kNames[static_cast<int>(s)];
}

void install(play::GameHost* host) { g.host = host; }

float mm(float v) { return v / touch_controls::mm_per_height(); }

void capture(uint64_t base, bool full) {
    const view_projection::View v = view_projection::capture(base, 0);
    float cr[kMaxCreatures][3], self[3] = {};
    size_t nc = 0;
    if (const uint64_t pl = full ? aim::player() : 0; pl && guest::ok(pl + layout::kPosition, 12)) {
        const float px = guest::rd<float>(pl + layout::kPosition), py = guest::rd<float>(pl + layout::kPosition + 4),
                    pz = guest::rd<float>(pl + layout::kPosition + 8);
        self[0] = px, self[1] = py, self[2] = pz;
        float all[kMaxCreatures + 1][3];
        const size_t n = resident_census::positions(base, px, pz, kNearCreatures, all, kMaxCreatures + 1);
        for (size_t i = 0; i < n && nc < kMaxCreatures; ++i)   // the local player's own record is not a creature in the way
            if (std::hypot(all[i][0] - px, all[i][2] - pz) > kSelf || std::fabs(all[i][1] - py) > kSelf) std::copy(all[i], all[i] + 3, cr[nc++]);
    }
    std::lock_guard<std::mutex> lock(g.view_m);
    g.view = v;
    std::copy(&cr[0][0], &cr[0][0] + nc * 3, &g.creatures[0][0]);
    g.n_creatures = nc;
    std::copy(self, self + 3, g.self);
}

float view_distance() {
    std::lock_guard<std::mutex> lock(g.view_m);
    const view_projection::View& v = g.view;
    return v.valid ? std::hypot(v.look[0] - v.eye[0], v.look[1] - v.eye[1], v.look[2] - v.eye[2]) : 0.f;
}

// The ray at u, v passes through a creature's body (kBodyRadius, kBodyHeight) before it is kBodyPast past the aim's cell (its centre;
// no cell: past the ray's crossing of the player's ground plane, and only a body within kNearNoCell of the player); at: its position.
// ponytail: with no cell a body behind a wall within kNearNoCell still counts (no world ray test here).
bool creature_in_way(float u, float v, const int* cell, float at[3]) {
    float o[3], d[3];
    if (!finger_ray(u, v, o, d)) return false;
    const float dl = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
    if (!(dl > 0.f)) return false;
    float t_cell = 1e30f;   // along the unit ray
    std::lock_guard<std::mutex> lock(g.view_m);
    if (cell) {
        const float cc[3] = {static_cast<float>(cell[0]) * 100.f - 102350.f, static_cast<float>(cell[1]) * 100.f + 50.f,
                             static_cast<float>(cell[2]) * 100.f - 102350.f};
        t_cell = ((cc[0] - o[0]) * d[0] + (cc[1] - o[1]) * d[1] + (cc[2] - o[2]) * d[2]) / dl + kBodyPast;
    } else if (d[1] < 0.f) {
        t_cell = (o[1] - g.self[1]) / -d[1] * dl + kBodyPast;
    }
    for (size_t i = 0; i < g.n_creatures; ++i) {
        const float* c = g.creatures[i];
        if (!cell && std::hypot(c[0] - g.self[0], c[2] - g.self[2]) > kNearNoCell) continue;
        // the horizontal circle: |(o + s * d - c)_xz| = r, s in ray-direction units
        const float px = o[0] - c[0], pz = o[2] - c[2];
        const float a = d[0] * d[0] + d[2] * d[2], b = 2.f * (px * d[0] + pz * d[2]), k = px * px + pz * pz - kBodyRadius * kBodyRadius;
        const float disc = b * b - 4.f * a * k;
        if (a < 1e-9f || disc < 0.f) continue;
        const float s1 = (-b - std::sqrt(disc)) / (2.f * a), s2 = (-b + std::sqrt(disc)) / (2.f * a);
        if (s2 <= 0.f || s1 * dl >= t_cell) continue;   // behind the eye, or entered only past the cell
        const float y1 = o[1] + std::max(s1, 0.f) * d[1], y2 = o[1] + std::min(s2, t_cell / dl) * d[1];
        if (std::max(y1, y2) >= c[1] && std::min(y1, y2) <= c[1] + kBodyHeight) {
            std::copy(c, c + 3, at);
            return true;
        }
    }
    return false;
}

void world_finger(Track& t, const play::Finger& f, float pu, float pv, float dt, uint64_t now, Out& o) {
    const float slop = mm(kSlopMm);
    const auto moved = [&](float u0, float v0) { return std::hypot((t.u - u0) * f.aspect, t.v - v0) >= slop; };
    int cell[3];
    float body[3];
    if (!f.down) {
        switch (t.gesture) {
            case Gesture::Marker: {
                const Act a = touch_controls::effective(1);
                g.host->pulse(a);
                NXLOG_D(kTag, "world touch: marker lifted at %.3f,%.3f -> %s", t.u, t.v, play::act_info(a).name);
                break;   // the pointer is kept kAimKeepNs (frame)
            }
            case Gesture::Continuous: break;   // the move's bit is not set again: released; the pointer kept as for a marker
            case Gesture::Pending: {
                const bool still = !moved(t.lu, t.lv);
                const uint64_t held = f.up_ns - t.down_ns;
                // A quick tap at a low frame rate lifts before the aim answered its ray (it answers once a game frame; at 20 fps a 40 ms
                // tap sees no answer), or before any frame set it: the ray is set (the same ray keeps its answer) and asked now, else
                // the tap waits up to kTargetWaitNs for the answer (frame: settle_lifted).
                if (!t.plain && !t.target && still && held >= kMinTapNs && held <= kTapFullNs && (t.aimed || aim_at(t, now, o), !take_answer(t))) {
                    g.lifted = t, g.lifted_held = held, g.lifted_until = now + kTargetWaitNs;
                    NXLOG_D(kTag, "world touch: tap at %.3f,%.3f lifted before the aim answered: waiting", t.u, t.v);
                    break;
                }
                tap_lift(t, held, still);
                break;
            }
            default: clear_aim(); break;
        }
        return;
    }
    // A Pending finger's own ray is set before the aim is asked: the pointer of a marker lifted just before (kept kAimKeepNs, its answer
    // still standing) must not answer for this finger (a tap on the sky right after a move tap became a marker at the old cell). A new
    // ray bumps the aim's gen, so only an answer for this ray counts; with no ray the old pointer is dropped. The ray is set once and
    // kept while Pending: the view is captured every game tick, so a ray set again each frame differs while the camera moves (walking
    // with the stick) and the answer, recorded for the previous gen, never counted (no marker, no tap move).
    if (t.gesture == Gesture::Pending && !t.plain && !moved(t.lu, t.lv)) {
        if (t.aimed) o.aiming = true;
        else if (!(t.aimed = aim_at(t, now, o))) clear_aim();
    }
    switch (t.gesture) {
        case Gesture::Pending:
            if (moved(t.lu, t.lv)) {
                t.gesture = Gesture::Camera;
                if (!t.plain) clear_aim(), o.aiming = false;
            } else if (!t.plain && aim::pointer_target(cell) && creature_in_way(t.u, t.v, cell, body)) {
                t.plain = t.a_tap = true;   // a resident or other creature under the finger takes A, not a move on the block it stands on
                clear_aim();
                o.aiming = false;
                NXLOG_D(kTag, "world touch: creature in the way, tap (the creature at %.0f,%.0f,%.0f, cell %d,%d,%d behind it)", body[0], body[1],
                        body[2], cell[0], cell[1], cell[2]);
            } else if (!t.plain && aim::pointer_target(cell)) {
                t.target = true;
                std::copy(cell, cell + 3, t.cell);
                if (now - t.down_ns >= kAimHoldNs) {
                    t.gesture = Gesture::Marker;
                    t.su = t.u, t.sv = t.v, t.still_ns = t.seen_ns = now;
                    NXLOG_D(kTag, "world touch: marker at cell %d,%d,%d", cell[0], cell[1], cell[2]);
                }
            } else if (!t.plain && !t.target && now - t.down_ns >= kTargetWaitNs) {
                t.plain = true;
                clear_aim();
                o.aiming = false;
            }
            break;
        case Gesture::Marker:
            if (moved(t.su, t.sv)) t.su = t.u, t.sv = t.v, t.still_ns = now;
            if (aim::pointer_target(cell)) {
                t.seen_ns = now;
            } else if (now - t.seen_ns >= kTargetWaitNs) {   // the aim answers per game frame: one frame without an answer is no cancel
                t.gesture = Gesture::Cancelled;
                clear_aim();
                NXLOG_D(kTag, "world touch: marker cancelled (out of reach)");
                break;
            }
            if (now - t.still_ns >= kContinuousNs) {
                t.gesture = Gesture::Continuous;
                NXLOG_D(kTag, "world touch: continuous -> %s", play::act_info(touch_controls::effective(1)).name);
            }
            break;
        default: break;
    }
    if (t.gesture == Gesture::Camera) touch_move::camera_drag(t, f, pu, pv, dt, o, true);
    if (t.gesture == Gesture::Continuous) o.held |= 1ull << static_cast<int>(touch_controls::effective(1));
    if (t.gesture == Gesture::Marker || t.gesture == Gesture::Continuous) aim_at(t, now, o);   // Pending: set above
}

void settle_lifted(bool live, uint64_t now, Out& o, const Track* tracks, size_t count) {
    if (!g.lifted_until) return;
    if (!live) {
        g.lifted_until = 0;
        return;
    }
    if (!take_answer(g.lifted) && now < g.lifted_until) {
        o.aiming = true;
        return;
    }
    g.lifted_until = 0;
    // a world finger that landed meanwhile has set its own ray: the late decision must not clear it (a fast double tap on a block)
    const bool newer = std::any_of(tracks, tracks + count, [](const Track& t) {
        return t.side == Side::World && t.gesture == Gesture::Pending && t.aimed && !t.plain;
    });
    tap_lift(g.lifted, g.lifted_held, true, newer);
}

void drop_lifted() { g.lifted_until = 0; }

void clear_aim() {
    if (g.aim_until) aim::clear_pointer();
    g.aim_until = 0;
}

void aim_frame(bool aiming, uint64_t now) {
    if (aiming) g.aim_until = now + kAimKeepNs;
    else if (g.aim_until && now > g.aim_until) clear_aim();
}

void remember_cross(uint64_t now) {
    if (!touch_mode::visuals()) return;   // read by mode 2's landing only (on_bubble)
    if (touch_map::world_rect(touch_map::WorldPart::Bubble, g.cross)) g.cross_ns = now;
}

bool on_bubble(const play::Finger& f, uint64_t now) {
    if (!g.cross_ns) return false;
    float x, y;
    menu_picture::to_canvas(f.u, f.v, f.aspect, &x, &y);
    const bool in = x >= g.cross[0] && x <= g.cross[2] && y >= g.cross[1] && y <= g.cross[3];
    if (in && now - g.cross_ns > kCrossKeepNs && now - g.cross_ns < 3000 * kMs)   // the latch's margin, for tuning
        NXLOG_D(kTag, "world touch: on the cross's last rectangle, seen %.0f ms ago: past the %llu ms kept", static_cast<double>(now - g.cross_ns) / kMs,
                static_cast<unsigned long long>(kCrossKeepNs / kMs));
    return in && now - g.cross_ns <= kCrossKeepNs;
}

double cross_seen_ms(uint64_t now) { return static_cast<double>(now - g.cross_ns) / kMs; }

void reset() {
    clear_aim();
    g.cross_ns = 0;
    g.lifted_until = 0;
}

#if NXRT_TESTTOOLS
void creatures_lines(char* out, size_t size) {
    float c[kMaxCreatures][3];
    view_projection::View v;
    size_t n;
    {
        std::lock_guard<std::mutex> lock(g.view_m);
        n = g.n_creatures;
        std::copy(&g.creatures[0][0], &g.creatures[0][0] + n * 3, &c[0][0]);
        v = g.view;
    }
    const uint64_t pl = aim::player();
    const float px = pl ? guest::rd<float>(pl + layout::kPosition) : 0.f, pz = pl ? guest::rd<float>(pl + layout::kPosition + 8) : 0.f;
    size_t order[kMaxCreatures];
    for (size_t i = 0; i < n; ++i) order[i] = i;
    std::sort(order, order + n, [&](size_t a, size_t b) { return std::hypot(c[a][0] - px, c[a][2] - pz) < std::hypot(c[b][0] - px, c[b][2] - pz); });
    size_t at = 0;
    out[0] = 0;
    for (size_t j = 0; j < n && at < size; ++j) {
        const size_t i = order[j];
        const view_projection::Clip k = view_projection::to_clip(v, c[i]);
        float u = -1.f, w = -1.f;
        if (v.valid && k.w > view_projection::kNear) view_projection::to_picture(v, k, 1.f, 1.f, &u, &w);
        at += static_cast<size_t>(std::max(0, std::snprintf(out + at, size - at, "%.0f %.0f %.0f feet %.4f %.4f\n", c[i][0], c[i][1], c[i][2], u, w)));
    }
}
#endif

}  // namespace nxrt::games::pkp::touch_world
