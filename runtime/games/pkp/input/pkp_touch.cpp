// SPDX-License-Identifier: GPL-3.0-or-later
// Touch input (pkp_touch.h). Each frame starts with the touch mode's update (input/pkp_touch_mode.h): a swap ends every gesture under
// way, every finger still down (menu side too) presses nothing more until it lifts, a pending select is cancelled, a bag carry ends
// with B and the output is zero that frame; in Off the fingers are taken and dropped and the game-frame tick only services mouse-menu
// selection. Until the first game-frame tick after a swap has run (State::ticked) a finger that lands gets no side: the touch map's
// snapshot and picture are from before the swap. Play mode hands
// over every finger on the picture once a frame (play_game.h GameHost::fingers: those down, and once each one lifted since the last
// call). Each finger is logged under the tag "touch" when it lands ("finger down", with its
// picture point) and when it lifts ("finger up"); a finger that landed and lifted between two frames is logged as both.
// The game's top screen of player 1 (ui/pkp_screens.h) is read in the game-frame tick (the game thread, not the main thread; the main
// thread reads only the tick's ui/pkp_touch_map.h Snapshot) and logged when the screen, its kind or its entry count changes ("screens: top ..."; the bag's line shows the cursor it opened with,
// a cursor move logs nothing; the count catches a bag still being built, which first reads -1). The same tick runs the pending
// direct select (ui/pkp_select.h), reads what the touch map's entry rules need (ui/pkp_touch_map.h), holds the world's prompt list
// shown, or hidden in mode 2 (ui/pkp_touch_guide.h) and captures the render view the world's finger rays go through (render/pkp_view_projection.h).
//
// A finger belongs to one side from where it lands until it lifts (this file is the one owner of the finger list):
//   menu   a screen is on player 1's stack (touch_map::Snapshot::menu_up), or in the world it landed on a HUD entry or prompt the touch map knows
//          (the handy bag row, the prompt list, the move wheel's centre): the menu gestures (ui/pkp_menu_touch.h)
//   world  no screen and anything else: the gestures below
//   photo  photo mode is the top screen and it landed on none of its buttons or prompts: look and pinch (input/pkp_touch_photo.h),
//          in both touch modes; the look is the right stick as the world camera's, lifted past the photo camera's own dead zone
//   own    mode 2 only: it landed on one of the port's own round controls (touch_controls::hit): that control is held while it is down
//   pinch  mode 2 only: a world finger landing while another world finger is undecided or turning the camera; the two pinch
//          (input/pkp_touch_pinch.h) until one lifts, the other then presses nothing until it lifts. The stick's and the own
//          controls' fingers never join, a third world finger is none
//   grown  in the world on a prompt's grown thumb margin (ui/pkp_touch_map.h Where::grown): undecided until it lifts as a tap (the
//          prompt's button) or moves or is held (then the stick or the world, as it would have been without the margin)
//   edge   it landed within kEdgeBand of the picture's outer edge on no entry, prompt or page button: no gesture, no menu action (no
//          Back for a tap outside a menu's panels there). A hot, USB-connected touch panel can report hundreds of 30 to 60 ms
//          phantom contacts at its extreme edge, which would be A taps, ZR holds and camera turns; a thumb that starts the stick or
//          the camera lands further in.
// When a screen opens or closes, or the player is unloaded or loaded (a door), the gestures under way end: the menu side drops its
// gesture (screens only), the world side lets go of the sticks, the held buttons and the finger's aim, and the fingers still down
// press nothing more until they lift.
//
// World gestures (only while the local player is loaded, aim::player_live: not play mode's "in game", which drops while no camera takes look input): the
// stick and the camera in input/pkp_touch_move.h (touch mode Full: the stick; both modes: the camera), mode 2's world finger (aim,
// taps, marker, continuous) in input/pkp_touch_world.h. Full outside mode 2 (auto with no pad counted, the setting full with a pad)
// keeps upstream's stick zone, stick and world finger (touch_move *_full1: A on a tap, an aimed ZR on a hold). In touch mode Surfaces the pad plays the world: a finger anywhere in
// the world is the world side (a grown margin's fallback too), the camera and nothing else; the game's own parts (the menu side
// above, a grown margin's tap) take taps as in Full.
// A canceled finger (play::Finger::canceled) ends its gesture with no tap on either side.
// In mode 2 (the setting full with no pad), its own controls are drawn over the picture on foot (input/pkp_touch_controls.h: the frame publishes the move
// wheel and the interaction cross for them, the game-frame tick their visibility and the game's button for each action). A finger that
// lands on one is Side::Own (checked before the touch map, prompts and the stick) and holds that control until it lifts, wherever it
// slides: no chord, no stick. The stick's run bit is the game's button for Run, not a fixed B. A visuals() change that is no swap (forced
// Full, a pad attached or removed) lets go of the controls and their fingers only ("own: release all (touch visuals off|on)"), as do
// the controls hiding with no screen (an input lock: "own: release all (controls hidden)").
// Menu-side fingers get press feedback (ui/pkp_touch_feedback.h, from the menu gestures); world gestures get none.
// [play] log_status: " touch_us=<frame> touch_draw_us=<draw>", microseconds spent since the last status line in the feature's frame and
// game-frame tick, and in its overlay layer's draw (presenting thread): the cost shown in the status line.
// Logs: "world touch: let go (...)", "world touch: release all (...)", "world touch: landed on the interaction cross ...".
#include "input/pkp_touch.h"
#include "core/pkp_layout.h"
#include "input/pkp_aim.h"
#include "input/pkp_touch_controls.h"
#include "input/pkp_touch_edit.h"
#include "input/pkp_touch_layout.h"
#include "input/pkp_touch_mode.h"
#include "input/pkp_touch_move.h"
#include "input/pkp_touch_photo.h"
#include "input/pkp_touch_pinch.h"
#include "input/pkp_touch_visibility.h"
#include "input/pkp_touch_world.h"
#include "ui/pkp_menu_picture.h"
#include "ui/pkp_menu_touch.h"
#include "ui/pkp_screens.h"
#include "ui/pkp_select.h"
#include "ui/pkp_touch_drag.h"
#include "ui/pkp_touch_feedback.h"
#include "ui/pkp_touch_guide.h"
#include "ui/pkp_touch_map.h"
#include "ui/pkp_wheel_touch.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>

#include "nxrt/frame_limiter.h"
#include "nxrt/input.h"
#include "nxrt/log.h"

namespace nxrt::games::pkp {
namespace {

using play::Act;

constexpr const char* kTag = "touch";
constexpr size_t kMaxFingers = 16;   // play mode keeps at most 16 fingers (play_events.cpp)
constexpr float kSlop = touch_map::kTapSlop;   // a grown margin: a finger that moved less than this has not moved
constexpr uint64_t kTapNs = touch_map::kTapNs;   // a grown margin: a tap's longest contact
// Phantom contacts (see the header): the band at the picture's edge, in picture heights from each edge (16 px of a 1080 px picture,
// thinner than any finger that means to start a gesture there), and the shortest contact a world tap takes as a finger (phantoms run
// 30 to 60 ms, so the band does most of the work; a deliberate quick tap is about 50 ms and up).
constexpr float kEdgeBand = 0.015f;
constexpr uint64_t kMinTapNs = touch_map::kMinTapNs;

using touch_world::Gesture;
using touch_world::kMs;
using touch_world::Out;
using touch_world::Side;
using touch_world::side_name;
using touch_world::Track;

struct State {
    play::GameHost* host = nullptr;
    uint64_t base = 0;
    screens::Top top{};   // the top screen last logged, and its entry count (game thread only)
    int top_count = -2;   // -2: nothing logged yet (a count reads -1 when unknown)
    bool editing = false; // the layout editor had the fingers at the last frame (main thread)
    bool menu = false;    // a screen was on the stack at the last frame (main thread)
    bool live = false;    // the world gestures were live at the last frame (no screen, the player loaded)
    bool visuals = false; // touch_mode::visuals() at the last frame (main thread)
    Track tracks[kMaxFingers];
    size_t count = 0;
    uint64_t last_ns = 0;                  // the previous frame
    std::atomic<uint32_t> ticked{0};       // touch_mode::swaps() at the start of the last game-frame tick that ran in a touch mode
    float out[4] = {};                     // the last touch_output: lx, ly, rx, ry, and its held buttons (the probe's "x touch")
    uint64_t out_held = 0;
    float aspect = 0.f;                    // the picture's width / height at the last finger (the pinch's spread)
};
State g;

bool has(Side s) {
    return std::any_of(g.tracks, g.tracks + g.count, [s](const Track& t) { return t.side == s; });
}

bool in_edge_band(const play::Finger& f) {
    const float du = kEdgeBand / f.aspect;
    return f.u < du || f.u > 1.f - du || f.v < kEdgeBand || f.v > 1.f - kEdgeBand;
}

// The world finger a second one may pinch with (mode 2): one still undecided or turning the camera, not one aiming the move (a
// marker or a continuous hold keeps its gesture, the second finger is none).
Track* pinch_partner() {
    Track* t = std::find_if(g.tracks, g.tracks + g.count, [](const Track& k) { return k.side == Side::World; });
    return t != g.tracks + g.count && (t->gesture == Gesture::Pending || t->gesture == Gesture::Camera) ? t : nullptr;
}

// The side of a world finger outside the stick: the world (the camera, a tap, a hold), or none while another finger has it; in mode 2
// a second one makes the two a pinch (the first joins it at the landing), and a third while they pinch is none. Outside mode 2 a
// second one is none, as upstream: the first keeps turning the camera.
Side world_side() {
    if (has(Side::Pinch)) return Side::Dead;
    if (has(Side::World)) return touch_mode::visuals() && pinch_partner() ? Side::Pinch : Side::Dead;
    return Side::World;
}

// A finger landed as the second of a pinch: the world finger already down joins it. Its camera drag stops where it is (the smoothing
// dropped, so the view does not coast or jump), its aim is cleared and its tap or marker can no longer happen (a pinch finger presses
// nothing). A finger on the stick or on an own control is another side and never joins.
bool join_pinch(uint64_t landed) {
    Track* t = pinch_partner();
    if (!t) return false;
    touch_pinch::joined(t->id, t->gesture == Gesture::Camera, landed, FrameLimiter::now_ns());
    t->side = Side::Pinch;
    touch_move::stop_camera();
    if (t->aimed && !t->plain) touch_world::clear_aim();   // its own ray only (a lifted tap still waiting keeps its aim)
    return true;
}

// Every frame: the spread of the pinch's two fingers, in mm, while both are down. Once one lifts the pinch ends; the other stays a
// pinch finger pressing nothing until it lifts (no camera turn from it: no jump).
void pinch_frame() {
    const Track* p[2];
    size_t n = 0;
    for (size_t i = 0; i < g.count && n < 2; ++i)
        if (g.tracks[i].side == Side::Pinch) p[n++] = &g.tracks[i];
    if (n < 2) return touch_pinch::end(FrameLimiter::now_ns());
    const float aspect = g.aspect > 0.f ? g.aspect : 16.f / 9.f;
    touch_pinch::spread(std::hypot((p[0]->u - p[1]->u) * aspect, p[0]->v - p[1]->v) * touch_controls::mm_per_height(), FrameLimiter::now_ns());
}

// A new finger's side: menu with a screen up or on a HUD part the touch map knows, else the stick (full: touch mode Full only) or
// the world, else none. In the edge band only an entry's, a prompt's or a page button's own rectangle takes it (never a grown
// margin). In the world a prompt's grown margin leaves the finger undecided (Grown): it is that prompt only if it lifts as a tap, so
// a thumb landing just above the prompt list still starts the stick there in Full (the margin is weaker than the stick a thumb aims
// at), the camera in Surfaces. In photo mode a finger on its buttons or prompts (a finger's margin too) is a menu finger, anywhere else
// the photo side.
Side side_of(const play::Finger& f, bool menu, bool photo, Track* t, bool full) {
    using touch_map::Hit;
    const bool edge = in_edge_band(f);
    const bool m2 = touch_mode::visuals();   // mode 2's own controls, stick and world finger; Full outside it is upstream's
    if (m2) {   // mode 2's own controls come first: a finger on one holds that control until it lifts, wherever it slides
        t->own = touch_controls::hit(f.u, f.v, f.aspect);
        // still drawn over a screen that just opened (they hide at the next game tick) or fading out: the finger is the control's,
        // never the menu's or the world's beneath, and presses nothing
        if (t->own >= 0) return menu || !touch_controls::visible() ? Side::Dead : Side::Own;
    }
    if (menu && !edge && !photo) return Side::Menu;
    const touch_map::Where w = touch_map::at(f.u, f.v, f.aspect);
    if (photo) return w.hit == Hit::Prompt || w.hit == Hit::PageButton ? Side::Menu : edge ? Side::Edge : Side::Photo;
    const bool own = (w.hit == Hit::Entry || w.hit == Hit::Prompt || (menu && w.hit == Hit::PageButton)) && !w.grown;
    if (own) return Side::Menu;
    if (menu || edge) return Side::Edge;
    const bool stick = full && !has(Side::Stick) && (m2 ? touch_move::stick_landing(f, t) : touch_move::stick_landing_full1(f));
    const Side plain = stick ? Side::Stick : world_side();
    if (plain == Side::Pinch) return plain;   // the second finger of a pinch, a prompt's grown margin or not
    if (w.hit == Hit::Prompt && w.grown) {   // a grown margin, or the interaction cross (a tap on it presses, a drag from it is the world's)
        t->act = w.act;
        t->fallback = plain;
        feedback::press(w, screens::Top{0, 0, screens::Kind::None}, f.u, f.v, f.aspect);
        return Side::Grown;
    }
    return plain;
}

// A finger on a grown margin (Side::Grown): lifted as a tap (within the tap slop and time, not shorter than kMinTapNs) it presses the
// prompt's button; moved past the slop or held past a tap it becomes its fallback side from where it landed (the stick centred
// there, no jump), in this frame already. False: it was decided this frame and the caller goes on with its new side.
bool grown_finger(Track& t, const play::Finger& f, uint64_t now) {
    const uint64_t held = (f.down ? now : f.up_ns) - t.down_ns;
    const bool still = std::hypot((t.u - t.lu) * f.aspect, t.v - t.lv) <= kSlop;
    if (!f.down || !still || held > kTapNs) feedback::release();   // decided: its press ends
    if (!f.down) {
        if (still && held <= kTapNs && held >= kMinTapNs) {
            g.host->pulse(t.act);
            NXLOG_D(kTag, "world touch: tap at %.3f,%.3f on a prompt's grown margin -> %s", t.lu, t.lv, play::act_info(t.act).name);
        } else {
            NXLOG_D(kTag, "world touch: lift on a prompt's grown margin (%.1f ms, %s) -> nothing", static_cast<double>(held) / kMs,
                    still ? "still" : "moved");
        }
        return true;
    }
    if (still && held <= kTapNs) return true;
    t.side = t.fallback == Side::Stick && has(Side::Stick) ? world_side() : t.fallback;
    NXLOG_D(kTag, "world touch: the finger on a grown margin %s: %s", still ? "held" : "moved", side_name(t.side));
    return false;
}

// A screen opened or closed: every world gesture ends here, the world fingers press nothing more until they lift.
void let_go(const char* why) {
    bool any = false;
    for (size_t i = 0; i < g.count; ++i)
        if (g.tracks[i].side == Side::Stick || g.tracks[i].side == Side::World || g.tracks[i].side == Side::Grown ||
            g.tracks[i].side == Side::Own || g.tracks[i].side == Side::Pinch) {
            g.tracks[i].side = Side::Dead;
            any = true;
        }
    touch_move::stop_camera();
    touch_world::drop_lifted();   // a lifted tap waiting for the aim presses nothing
    touch_world::clear_aim();
    touch_controls::release_all(why);
    if (any) NXLOG_D(kTag, "world touch: let go (%s)", why);
}

// A touch mode swap: every finger still down, menu side included, presses nothing more until it lifts (Side::Dead is never handed
// to the menu gestures, so its lift is no tap and no Back); the camera's smoothing and the finger's aim are dropped.
void release_all(const char* why) {
    for (size_t i = 0; i < g.count; ++i) g.tracks[i].side = Side::Dead;
    touch_move::stop_camera();
    touch_world::drop_lifted();
    touch_world::clear_aim();
    touch_controls::release_all(why);
    NXLOG_I(kTag, "world touch: release all (%s)", why);
}

// The own controls went away with no swap (visuals() moved, or they hide with no screen: an input lock): a finger on one presses
// nothing more until it lifts.
void drop_own(const char* why) {
    for (size_t i = 0; i < g.count; ++i)
        if (g.tracks[i].side == Side::Own) g.tracks[i].side = Side::Dead;
    touch_controls::release_all(why);
}

void output(float lx, float ly, float rx, float ry, uint64_t held) {
    g.host->touch_output(lx, ly, rx, ry, held);
    g.out[0] = lx;
    g.out[1] = ly;
    g.out[2] = rx;
    g.out[3] = ry;
    g.out_held = held;
}

// The cost for the status line: each timed call adds its own time to one sum, read and zeroed by status_text.
std::atomic<uint64_t> g_frame_ns{0}, g_draw_ns{0};
struct Timed {
    std::atomic<uint64_t>& sum;
    const uint64_t t0 = FrameLimiter::now_ns();
    ~Timed() { sum += FrameLimiter::now_ns() - t0; }
};

void frame(bool, double, play::GameFrame*) {
    const Timed timed{g_frame_ns};
    if (!g.host) return;
    const uint64_t now = FrameLimiter::now_ns();
    const bool swapped = touch_mode::update(g.host, now);
    // The guard is read before the snapshot: a tick storing `ticked` after the read leaves this frame stale with a newer snapshot,
    // never fresh with the pre-swap one.
    const bool stale = g.ticked.load() != touch_mode::swaps();   // no game-frame tick since the swap: the snapshot is from before it
    const bool off = touch_mode::now() == touch_mode::Mode::Off;
    touch_map::Snapshot snap{};   // this frame's one read (none in Off, unless for the swap's carry check)
    if (swapped || !off) snap = touch_map::snapshot();
    if (swapped) {   // a swap: every gesture under way ends, nothing stays pressed
        menu_touch::reset(g.host, &snap);
        touch_photo::reset();
        touch_pinch::reset();   // a step's clicks still due are dropped (in Off the tick that would send them does not run)
        select::cancel_pending();   // any requester's: in Off the tick that would run it does not run, it must not run after Off
        release_all("touch mode swap");
        output(0, 0, 0, 0, 0);
    }
    // visuals() moved with no swap (forced Full, a pad attached or removed): the own controls go or come. A finger on one presses
    // nothing more until it lifts; the world gestures (stick, camera, marker, continuous) go on. The overlay reads visuals() itself.
    if (const bool vis = touch_mode::visuals(); vis != g.visuals) {
        g.visuals = vis;
        if (!swapped) drop_own(vis ? "touch visuals on" : "touch visuals off");
        if (!vis) touch_edit::end("own controls off", now);
        touch_pinch::reset();   // mode 2 came or went: no step left to fire later
    }
    menu_picture::keep(!off);
    // Off: the fingers are still taken every frame (play mode collects them only from the first call on) and dropped, so none waits
    // for a swap; one that lands now is tracked without a gesture, so it stays without one after a swap until it lifts
    play::Finger f[kMaxFingers];
    const size_t n = g.host->fingers(f, kMaxFingers);
    if (n) touch_controls::set_picture_mm(f[0].height_mm), g.aspect = f[0].aspect;   // the mm below hold with the controls not drawn
    if (off) {
        input::mouse_touch_aim(true);
        for (size_t i = 0; i < n; ++i) {
            Track* t = std::find_if(g.tracks, g.tracks + g.count, [&](const Track& k) { return k.id == f[i].id; });
            if (t == g.tracks + g.count && f[i].down && g.count < kMaxFingers) g.tracks[g.count++] = Track{f[i].id};
            else if (t != g.tracks + g.count && !f[i].down) *t = g.tracks[--g.count];
        }
        return;
    }
    touch_move::camera_keys();
    const bool full = touch_mode::now() == touch_mode::Mode::Full, m2 = touch_mode::visuals();
    const float dt = g.last_ns ? std::clamp(static_cast<float>(now - g.last_ns) * 1e-9f, 1.f / 240.f, 0.1f) : 1.f / 60.f;
    g.last_ns = now;
    const bool menu_moved = snap.menu_up() != g.menu;
    if (menu_moved) {
        menu_touch::reset(g.host, &snap);
        touch_photo::reset();
        let_go(g.menu ? "the screen closed" : "a screen opened");
        g.menu = !g.menu;
    }
    const bool live = !g.menu && snap.player_live;
    if (live != g.live) {   // a door or area load (the player is not loaded meanwhile): a finger held through it gets no gesture
        // (mode 2: not again for the screen that just closed: its let_go ran, and a second one ended a move change's settle by the
        // wheel; mode 1 lets go twice, as upstream)
        if (!g.menu && (!menu_moved || !touch_mode::visuals())) let_go(live ? "the player is loaded" : "the player is not loaded");
        g.live = live;
    }
    // the world rule failed with no screen (an input lock: a cutscene, an item given): a held control must not stay held under it
    // (screens: let_go). Not for a hide by the HUD rule alone (a stall can look like the HUD gone; the finger keeps its
    // control until it lifts), nor while a move change runs (its wheel hides the controls a tick before the screen shows: dropping
    // would end it with L let go)
    // A real hide (the HUD absent over 1 s in fresh pictures: a load) lets go too: a finger held through a 14 s load pressed on unseen
    if (has(Side::Own) && touch_mode::visuals() && (!touch_visibility::world() || touch_visibility::real_hide()) && !touch_controls::changing_move())
        drop_own(touch_visibility::world() ? "controls hidden: the game's HUD gone over 1 s" : "controls hidden");
    if (touch_mode::visuals()) touch_pinch::tick(now, snap.player_live);   // mode 2 only (no pinch, no lines in mode 1)
    touch_map::remember();
    touch_world::remember_cross(now);
    touch_layout::frame();
    touch_controls::frame(g.host, now, snap.top.kind == screens::Kind::Title);
    input::mouse_touch_aim(!m2);   // mode 2 moves the camera from the finger itself: SDL's emulated mouse motion of the same finger would turn it twice
    if (touch_edit::active()) {   // the layout editor has every finger: nothing reaches the game meanwhile
        if (!g.editing) {
            g.editing = true;
            release_all("layout editor");
            menu_touch::reset(g.host, &snap);   // a finger still on a prompt lifts in the editor, where they do not see it
            touch_photo::reset();
            touch_pinch::reset();
        }
        g.count = 0;
        touch_edit::frame(f, n, now);
        output(0, 0, 0, 0, 0);
        return;
    }
    g.editing = false;
    const bool photo = snap.top.kind == screens::Kind::Photo;
    play::Finger mf[kMaxFingers], pf[kMaxFingers];
    bool landed[kMaxFingers];
    size_t mn = 0, pn = 0;
    Out o;
    bool joined = false;   // a pinch began this frame: its first finger's drag of this frame (already in o) turns nothing
    for (size_t i = 0; i < n; ++i) {
        const auto id = static_cast<unsigned long long>(f[i].id);
        Track* t = std::find_if(g.tracks, g.tracks + g.count, [&](const Track& k) { return k.id == f[i].id; });
        const bool fresh = t == g.tracks + g.count;
        if (fresh) {
            if (g.count == kMaxFingers) continue;
            if (f[i].down_ns <= touch_edit::ended_ns()) continue;   // landed in the layout editor: presses nothing until it lifts
            // where it landed, not where it is by now (a finger can move before the first frame that sees it)
            play::Finger landing = f[i];
            landing.u = f[i].down_u;
            landing.v = f[i].down_v;
            Track nt{f[i].id, Side::Dead, Gesture::Pending, landing.u, landing.v, landing.u, landing.v, f[i].down_ns, landing.u, landing.v};
            if (!stale) nt.side = side_of(landing, g.menu, photo, &nt, full);   // before the new slot counts: it still holds a lifted finger's track
            // the touch map takes the cross as a grown prompt (Surfaces: a tap presses its button); in Full it is the world finger's rule
            // below (a tap is A, nothing aims), so the side it would have had without the cross
            if (m2 && nt.side == Side::Grown && touch_world::on_bubble(landing, now)) {
                feedback::release();
                nt.side = nt.fallback;
            }
            if (m2 && nt.side == Side::World && touch_world::on_bubble(landing, now)) {
                nt.plain = nt.a_tap = true;
                NXLOG_D(kTag, "world touch: landed on the interaction cross: no aim (seen %.0f ms ago)", touch_world::cross_seen_ms(now));
            }
            if (nt.side == Side::Pinch) joined |= join_pinch(nt.id);
            t = &g.tracks[g.count++];
            *t = nt;
            NXLOG_D(kTag, "finger down id=%llu u=%.3f v=%.3f (%s)", id, landing.u, landing.v, side_name(t->side));
        }
        if (!f[i].down) NXLOG_D(kTag, "finger %s id=%llu", f[i].canceled ? "canceled" : "up", id);
        const float pu = t->u, pv = t->v;
        t->u = f[i].u;
        t->v = f[i].v;
        if (t->side == Side::Own) {
            touch_controls::press(static_cast<touch_controls::Id>(t->own), f[i], now, fresh);   // fresh, moving, lifted or canceled
        } else if (f[i].canceled && t->side != Side::Menu) {
            // released for it (Finger::canceled): its gesture ends with no tap, a held button or stick is let go below
            if (t->side == Side::Grown) feedback::release();
        } else if (live && t->side == Side::Grown && grown_finger(*t, f[i], now)) {
            // still undecided, or lifted
        } else if (t->side == Side::Menu) {
            mf[mn] = f[i];
            landed[mn++] = fresh;
        } else if (t->side == Side::Photo) {
            if (photo) pf[pn++] = f[i];   // a screen over photo mode (its emote wheel): the finger waits, pressing nothing
        } else if (live && t->side == Side::Stick) {
            if (m2) touch_move::stick_finger(*t, f[i], o);
            else touch_move::stick_finger_full1(*t, f[i], o);
        } else if (live && t->side == Side::World) {
            if (m2) touch_world::world_finger(*t, f[i], pu, pv, dt, now, o);
            else if (full) touch_move::world_finger_full1(*t, f[i], pu, pv, dt, now, o);
            else touch_move::surfaces_finger(*t, f[i], pu, pv, dt, o);
        }
        if (!f[i].down) *t = g.tracks[--g.count];
    }
    if (m2) touch_world::settle_lifted(live, now, o, g.tracks, g.count);
    touch_move::run_frame(m2, live, now, o);
    if (joined) o.dragging = o.aiming = false;
    if (m2) pinch_frame();   // mode 2 only: no pinch and no "pinch:" lines in mode 1
    menu_touch::frame(g.host, snap, mf, landed, mn, now);
    o.held |= menu_touch::held();
    touch_photo::Out po;
    touch_photo::frame(pf, pn, dt, &po);
    if (po.looking) touch_move::photo_look(po.vx, po.vy, o);
    o.held |= po.held;
    feedback::frame(snap.top);
    touch_world::aim_frame(o.aiming, now);
    float rx, ry;
    touch_move::camera(o, photo, &rx, &ry);
    touch_controls::set_stick(o.stick, o.stick_uv[0], o.stick_uv[1], o.stick_uv[2], o.stick_uv[3]);
    wheel_touch::output(now, &o.lx, &o.ly, &o.held);   // a wheel slot's tap (the menu side): its stick and A
    output(o.lx, o.ly, rx, ry, o.held | touch_controls::held(now));
}

void top_line(const touch_map::Snapshot& s, char* out, size_t size) {
    const screens::Top& t = s.top;
    switch (t.kind) {
        case screens::Kind::Bag: std::snprintf(out, size, "bag sel %d count %d", s.sels[0].selected, s.sels[0].count); break;
        case screens::Kind::Title:
        case screens::Kind::Other: std::snprintf(out, size, "%s cls 0x%x", screens::kind_name(t.kind), t.cls); break;
        default: std::snprintf(out, size, "%s", screens::kind_name(t.kind)); break;
    }
}

void game_frame(::Ctx* c) {
    const Timed timed{g_frame_ns};
    const uint32_t swaps = touch_mode::swaps();   // read before the mode: a swap between the two leaves the guard up one tick more
    const touch_mode::Mode mode = touch_mode::now();
    if (mode == touch_mode::Mode::Off) {
        touch_drag::tick(false);   // a swap to Off mid-drag: the count's translation goes back (once; nothing more to do after)
        select::tick(c, g.base);
        if (screens::menu_up(g.base)) touch_map::tick(c, g.base, aim::player_live());
        return;
    }
    const bool live = aim::player_live();
    select::tick(c, g.base);
    touch_map::tick(c, g.base, live);
    const touch_map::Snapshot s = touch_map::snapshot();
    touch_drag::tick(s.top.kind == screens::Kind::Bag && s.bag_state == layout::kBagCarrying);
    touch_controls::tick(c, g.base, !s.menu_up() && live);
    // the list held hidden in mode 2 (own controls), held shown in Full with a pad, the game's own in Surfaces
    touch_guide::tick(c, g.base, !s.menu_up() && live,
                      touch_mode::visuals() ? touch_guide::Hold::Hidden
                      : mode == touch_mode::Mode::Full ? touch_guide::Hold::Shown : touch_guide::Hold::None);
    touch_world::capture(g.base, touch_mode::visuals());   // the characters near the player: mode 2's world finger only
    const screens::Top& t = s.top;
    g.ticked.store(swaps);
    const int n = t.kind == screens::Kind::Bag ? s.sels[0].count : -1;
    if (t.screen == g.top.screen && t.kind == g.top.kind && n == g.top_count) return;
    g.top = t;
    g.top_count = n;
    char line[64];
    top_line(s, line, sizeof line);
    NXLOG_I(kTag, "screens: top %s", line);
}

void install(const FeatureInstall& in) {
    g.host = in.host;
    g.base = in.base;
    touch_world::install(in.host);
    touch_move::install(in.host);
    touch_pinch::install(in.host);
    touch_map::install(in.base);
    touch_drag::install(in);
    touch_guide::install();
    menu_touch::install();
    feedback::install(in.host);
    touch_controls::settings(in.settings);
}

void settings_changed(const play::Settings& s) { touch_controls::settings(s); }

void remove() {
    touch_edit::end("touch feature removed", g.last_ns);
    input::mouse_touch_aim(true);
    menu_picture::keep(false);
    menu_touch::reset(nullptr, nullptr);
    touch_drag::remove();
    touch_photo::reset();
    feedback::remove();
    touch_world::reset();
    touch_controls::release_all("touch feature removed");
    if (g.host) output(0, 0, 0, 0, 0);
    g.host = nullptr;
    touch_world::install(nullptr);
    touch_move::install(nullptr);
    touch_pinch::reset();
    touch_pinch::install(nullptr);
    g.base = 0;
    g.menu = g.live = false;
    g.count = 0;
    g.top = {};
    g.top_count = -2;
    touch_move::reset();
    g.last_ns = 0;
}

}  // namespace

play::Act system_back() {
    // Read here, not from the tick's snapshot: the snapshot is not ticked in touch mode Off, and back works in every mode.
    return screens::top(g.base, 0).kind != screens::Kind::None ? play::Act::BtnB : play::Act::None;
}

void touch_status(char* out, size_t size) {
    std::snprintf(out, size, "out %.2f %.2f %.2f %.2f held 0x%llx", g.out[0], g.out[1], g.out[2], g.out[3],
                  static_cast<unsigned long long>(g.out_held));
}

#if NXRT_TESTTOOLS
void creatures_lines(char* out, size_t size) { touch_world::creatures_lines(out, size); }
#endif

// The overlay layer: the press feedback's highlight (ui/pkp_touch_feedback.h), then mode 2's own controls on top (input/pkp_touch_controls.h);
// neither turns active in touch mode Off.
namespace {
bool overlay_active() { return feedback::overlay_active() || touch_controls::overlay_active(); }

void overlay_draw(gfx::OverlayCanvas& c) {
    const Timed timed{g_draw_ns};
    feedback::overlay_draw(c);
    touch_controls::overlay_draw(c);
}
void status_text(char* buf, size_t n) {
    std::snprintf(buf, n, " touch_us=%llu touch_draw_us=%.1f", static_cast<unsigned long long>(g_frame_ns.exchange(0) / 1000),
                  static_cast<double>(g_draw_ns.exchange(0)) / 1000.0);   // the draw is a few canvas calls: under 1 us a frame
}
}  // namespace

const Feature kTouchFeature = {.name = "touch",
                               .install = &install,
                               .remove = &remove,
                               .frame = &frame,
                               .game_frame = &game_frame,
                               .settings_changed = &settings_changed,
                               .status_text = &status_text,
                               .overlay_active = &overlay_active,
                               .overlay_draw = &overlay_draw};

}  // namespace nxrt::games::pkp
