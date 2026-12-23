// SPDX-License-Identifier: GPL-3.0-or-later
// Game layer, native touch: from a finger to a target (pkp_touch_map.h). Three sources, each read on its own thread:
// - the top screen and the numbers its entry rules need (bag ranges and page, the choice count), read in the game-frame tick (the
//   choice count needs a game call) and kept for the main thread;
// - the panes of the pane scanner's last complete picture (ui/pkp_menu_picture.h, main thread);
// - which button each key guide part stands for, recorded by part layout when the game fills the part (key guide client, guest
//   thread); the parts themselves are panes of the kept picture.
// The entry rules: pkp_touch_map_entries.cpp; the key guide records, prompts and own buttons: pkp_touch_map_prompts.cpp.
#include "ui/pkp_touch_map_internal.h"
#include "core/pkp_guest.h"
#include "core/pkp_layout.h"
#include "input/pkp_touch_mode.h"
#include "ui/pkp_screens.h"
#include "ui/pkp_wheel_touch.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>

#include "nxrt/log.h"

namespace nxrt::games::pkp::touch_map {

detail::State detail::g;

using namespace detail;

namespace {

using guest::ok;
using guest::rd;

// The kinds with no adapter for their lists (their L / R header parts are page buttons only when the screen under them draws none).
bool unmapped_kind(const Screen& sc) {
    return sc.kind == Kind::Other || sc.kind == Kind::Photo || ((sc.kind == Kind::Dex || sc.kind == Kind::Tips || sc.kind == Kind::Settings ||
                                                                 sc.kind == Kind::Challenges || sc.kind == Kind::Shop || sc.kind == Kind::PcItems) && !sc.list);
}


// The frame of the game's common window (Requests, DLC, the Pokedex, the PC), in canvas pixels: the red frame is
// drawn at 60..1859 x 56..1023 (Requests) / 1012 (Pokedex) and the PC's outline at 60..1860 (phone shots at layout scale 1, a few
// pixels of slack). Its top is the canvas's: the header's tab icons stand above the frame. Beside, above or below it is outside.
bool in_window(float px, float py) { return px >= 56.f && px <= 1864.f && py >= 0.f && py <= 1028.f; }

// The kinds drawn in the common window (in_window is their panel).
bool window_kind(Kind kind) {
    return kind == Kind::Requests || kind == Kind::Dlc || kind == Kind::Dex || kind == Kind::PcTop || kind == Kind::Tips ||
           kind == Kind::Settings || kind == Kind::Challenges || kind == Kind::Shop || kind == Kind::PcItems;
}

// Inside a panel of the top screen. Bag, main menu, unmapped screens: a kept pane under the point that is not a full-screen backdrop
// (the main menu's frame covers the canvas) nor a key guide part (a prompt's own frame and icons: the prompt row is no panel).
// World: the HUD pouch only (the panes of a screen closing over it still draw for a moment). Requests, DLC, the Pokedex: drawn in a
// full-canvas window whose panes cover the canvas, so inside its frame (in_window); the PC too. Choice boxes: see choice_window.
bool in_panel(const std::vector<Pane>& panes, const std::vector<Layout>& layouts, const Guides& guides, Kind kind, float px,
              float py) {
    constexpr float kBackdrop = 0.9f * menu_picture::kCanvasW * menu_picture::kCanvasH;
    if (window_kind(kind)) return in_window(px, py);
    for (const Pane& p : panes) {
        if (!p.contains(px, py) || p.area() >= kBackdrop || (kind == Kind::None && p.lay_id != layout::kLayHandyRow)) continue;
        if (kind != Kind::None && guides.of(p, layouts)) continue;   // a part of a recorded prompt
        return true;
    }
    return false;
}


// The world's prompt list recalled while the game hides it (after a screen closes the list stays hidden for about 1 s at any frame
// rate, the player's state lacking its "guide may show" bit, and a tap on Bag would be a stick touch). Main thread only.
// The list is the prompt widget that shows the Menu prompt (Plus); its frames and buttons are kept from the last current world
// picture taken while the game's list read shown (state 2, set_prompt_list_shown from ui/pkp_touch_guide.cpp: while it hides or
// shows its frames slide, the Bag frame was seen at x -55). While it does not read shown and it did, or the world came back, less
// than kRecallMs ago, a point on a kept frame (no prompt of the picture took it first) is that prompt, as a grown margin
// (Where::grown: a tap presses it, a drag is what it would have been without it, the edge band and kMinTapNs apply). Its button is
// pressed as the pad would press it: the pad's X opens the bag 0.24 s after a close at 20 fps, the list still hidden.
// kRecallMs covers Full, where ui/pkp_touch_guide.cpp holds the list shown (back 1.05 to 1.6 s after a close): a list hidden longer is
// one the game hides on purpose, and a tap there is the world's. Surfaces does not hold the list (the game kept it hidden 4 to 6 s
// after a bag close on a phone) and a world tap there does nothing, so the recall has no time limit: it is off while the list reads
// shown or a screen is up, every part of the current picture is looked at first, and the frames are the list's own from its last shown
// picture. In both modes the kept frames are dropped while the player is not loaded (a door or area load: they are another place's).
// In mode 2 (touch_mode::visuals()) none are kept and those kept are dropped: the list is held hidden (ui/pkp_touch_guide.h).
constexpr auto kRecallMs = std::chrono::milliseconds(2000);
struct Recall {
    uint64_t widget = 0;
    std::vector<Pane> frames;
    std::vector<Act> acts;
    std::chrono::steady_clock::time_point seen{}, world_since{}, kept_at{};
    Kind last_kind = Kind::None;
};
Recall rc;
std::atomic<bool> g_list_shown{false};   // written by the game-frame tick (touch_guide), read on the main thread

bool recall_at(float px, float py, Where* w) {
    if (rc.frames.empty()) return false;
    const auto now = std::chrono::steady_clock::now();
    const bool timed = touch_mode::now() != touch_mode::Mode::Surfaces;
    if (g_list_shown.load(std::memory_order_relaxed) ||
        (timed && now - rc.seen > kRecallMs && now - rc.world_since > kRecallMs))
        return false;
    for (size_t i = 0; i < rc.frames.size(); ++i) {
        if (!rc.frames[i].contains(px, py)) continue;
        w->hit = Hit::Prompt;
        w->act = rc.acts[i];
        w->grown = true;
        set_pane(w, rc.frames[i]);
        // its shape: the list's button icon, 48 px at 19, 12 inside the frame (pane dump 2026-11-30: frame 30,1003, icon 49,1015)
        w->x0 = rc.frames[i].x0 + 19.f; w->y0 = rc.frames[i].y0 + 12.f; w->x1 = w->x0 + 48.f; w->y1 = w->y0 + 48.f;
        return true;
    }
    return false;
}

// Mode 2: on a screen with no adapter (kind Other) a tap beside the screen closes it with B, as its
// own Close / Back / Cancel prompt does, when (a) the screen draws its own B prompt in the current picture, a key guide part of one
// of its own layouts (a screen with no B prompt never gets a blind B, also over a screen whose B prompt still draws under it: the DLC
// items dialog over the DLC screen), (b) its class is not one of layout::kClsNoOutside (minigames, text input, passcode, character
// creation; the title is a kind of its own), (c) the point is outside the bounding box of the screen's own panes. Its own panes:
// those of the layouts that were not in the picture before it came on top (Own: the world HUD drawn under it does not widen the box;
// a sub-screen's layouts closing over it stay out of it), grouping panes (layout::kHeadGroup) included (they only widen it: the safe side), not a
// backdrop (0.9 of the canvas) and not a key guide part's layout (the prompt row is no panel). The box, not the panes one by one: a cell the
// picture does not hold (the craft catalog's) lies inside its catalog's frame, so a tap on it is never outside. The wheels (class
// layout::kClsWheel) take a ring instead: outside farther than the ring's radius plus a slot from its centre and on none of its own
// panes (a slot's label), and need no drawn B prompt (a wheel always closes on B; its prompt row is shared with the world's and reads
// as drawn before the wheel opened while the handy bag is hidden). Mode 2 only (no pad to fall back on); the screen must have been on top kOutsideSettle and a picture kept
// after that (an opening screen's panes scale in). Logged once per screen 1 s after it came on top: "touch map: unmapped box (cls
// 0x.., box ..., B prompt of its own yes / no)", with each pane it was built from the first time its class shows; at its first tap that
// reaches the rule: "touch map: unmapped outside (cls 0x.., box or ring ..., B prompt yes / no)".
constexpr auto kOutsideSettle = std::chrono::milliseconds(300);
constexpr size_t kOwnScreens = 4;   // screens on the stack at once whose "before" sets are kept (a picker over the craft screen: 2)
struct Own {
    uint64_t screen = 0;
    uint32_t cls = 0;
    bool frozen = false;   // a picture after the screen came on top was seen: its set is final
    std::shared_ptr<const std::vector<uint64_t>> before;   // the layouts drawn before it came on top, sorted
};
struct OwnState {
    Own own[kOwnScreens];
    size_t next = 0;
    uint64_t logged_screen = 0, box_screen = 0;   // the screen last logged by unmapped_outside / log_own_box
    uint32_t logged_cls = 0, box_cls = 0;
    std::chrono::steady_clock::time_point logged_since{}, box_since{};
    std::vector<uint32_t> box_classes;   // the classes whose box panes were logged (log_own_box)
};
OwnState os;   // main thread

Own* own_of(uint64_t screen, uint32_t cls) {
    for (Own& o : os.own)
        if (o.screen == screen && o.cls == cls && screen) return &o;
    return nullptr;
}

// Main thread, every frame (remember): the world clears the sets; a screen keeps the set of its first time on top (back on top after
// a sub-screen closed, the picture before still holds the sub-screen's layouts).
void track_own(Kind kind, uint64_t screen, uint32_t cls, std::chrono::steady_clock::time_point since) {
    if (kind == Kind::None) {
        for (Own& o : os.own) o = {};
        return;
    }
    const menu_picture::Picture& s = menu_picture::picture();
    Own* o = own_of(screen, cls);
    if (s.at >= since) {
        if (o) o->frozen = true;
        return;
    }
    if (o && o->frozen) return;
    if (!o) {
        o = &os.own[os.next];
        os.next = (os.next + 1) % kOwnScreens;
        *o = {screen, cls, false, {}};
    }
    o->before = menu_picture::drawn_layouts();
}

// The screen's own box (unmapped_outside) from a picture: its own panes' bounding box, whether the point is on one of them, and
// whether it shows a fresh B prompt of its own: a key guide part of one of its own layouts, or one whose run of fills began since it
// came on top (the main menu's prompt row widget is refilled with the Camera hub's prompts when the hub opens over it). A B prompt of
// the screen underneath, drawn before and not refilled since, never counts (the DLC items dialog over the DLC screen has none of its
// own), nor does one of the world's prompt widgets, which refill every frame since before the screen opened (the handy row's put-away prompt
// with an item in hand), nor any B prompt while the screen has no before set (it cannot tell its own layouts). log:
// each pane it was built from (rule 8).
struct OwnBox {
    float b[4] = {1e9f, 1e9f, -1e9f, -1e9f};
    bool any = false, on_pane = false, b_prompt = false;
    size_t panes = 0;
};
OwnBox own_box(const std::vector<Pane>& panes, const std::vector<Layout>& layouts, const Screen& sc, const Own* o, float px, float py,
               bool log) {
    constexpr float kBackdrop = 0.9f * menu_picture::kCanvasW * menu_picture::kCanvasH;
    constexpr size_t kLogPanes = 80;
    const auto before = [&](const Pane& p) {
        return o && o->before && std::binary_search(o->before->begin(), o->before->end(), layouts[static_cast<size_t>(p.lay)].ptr);
    };
    std::vector<int> guide_lays;   // the layout instances that draw a key guide pill
    for (const Pane& p : panes)
        if (head_is(p.name, layout::kHeadKeyGuidePill)) guide_lays.push_back(p.lay);
    const Guides guides;
    OwnBox r;
    for (const Pane& p : panes) {
        if (p.lay < 0 || static_cast<size_t>(p.lay) >= layouts.size()) continue;
        const bool was = before(p);
        if (const Guide* gd = name_hash(p.name) == layout::kNameFrame ? guides.of(p, layouts) : nullptr;
            gd && guides.act(*gd) == Act::BtnB && o && o->before && (!was || gd->run >= sc.since))
            r.b_prompt = true;
        if (was) continue;
        if (p.area() <= 0.f || p.area() >= kBackdrop || std::find(guide_lays.begin(), guide_lays.end(), p.lay) != guide_lays.end()) continue;
        r.b[0] = std::min(r.b[0], p.x0); r.b[1] = std::min(r.b[1], p.y0); r.b[2] = std::max(r.b[2], p.x1); r.b[3] = std::max(r.b[3], p.y1);
        r.any = true;
        r.on_pane = r.on_pane || p.contains(px, py);
        if (log && r.panes < kLogPanes)
            NXLOG_I(kTag, "touch map: unmapped box pane %u/%u '%s' %.0f,%.0f..%.0f,%.0f", p.lay_id, p.lay_sub, p.name, p.x0, p.y0, p.x1, p.y1);
        ++r.panes;
    }
    if (log && r.panes > kLogPanes) NXLOG_I(kTag, "touch map: unmapped box: %zu more panes not logged", r.panes - kLogPanes);
    return r;
}

bool unmapped_screen(const Screen& sc) {
    return touch_mode::visuals() && sc.kind == Kind::Other &&
           std::find(std::begin(layout::kClsNoOutside), std::end(layout::kClsNoOutside), sc.cls) == std::end(layout::kClsNoOutside);
}
bool settled(const Screen& sc) {
    return std::chrono::steady_clock::now() >= sc.since + kOutsideSettle && menu_picture::picture().at >= sc.since + kOutsideSettle;
}

// Main thread, every frame (remember): an unmapped screen on top kBoxLogAfter (its open animation over; a move change's wheel is gone
// by then) logs its own box once, before any tap, and the panes it is built from on the first time its class is on top this run (the
// craft catalog's box is proven from a tester log).
constexpr auto kBoxLogAfter = std::chrono::milliseconds(1000);
void log_own_box(const Screen& sc) {
    const int age = menu_picture::age_ms();
    if (!unmapped_screen(sc) || std::chrono::steady_clock::now() < sc.since + kBoxLogAfter || menu_picture::picture().at < sc.since + kBoxLogAfter ||
        age < 0 || age > kPictureMaxMs)
        return;
    if (os.box_screen == sc.screen && os.box_cls == sc.cls && os.box_since == sc.since) return;
    const bool first = std::find(os.box_classes.begin(), os.box_classes.end(), sc.cls) == os.box_classes.end();
    if (first) os.box_classes.push_back(sc.cls);
    os.box_screen = sc.screen;
    os.box_cls = sc.cls;
    os.box_since = sc.since;
    const menu_picture::Picture& s = menu_picture::picture();
    const Own* o = own_of(sc.screen, sc.cls);
    const OwnBox r = own_box(s.panes, s.layouts, sc, o, -1e9f, -1e9f, first);
    NXLOG_I(kTag, "touch map: unmapped box (cls 0x%x, box %.0f,%.0f..%.0f,%.0f from %zu own panes, B prompt of its own %s, %s before set)",
            sc.cls, r.b[0], r.b[1], r.b[2], r.b[3], r.panes, r.b_prompt ? "yes" : "no", o && o->before ? "with a" : "no");
}

bool unmapped_outside(const std::vector<Pane>& panes, const std::vector<Layout>& layouts, const Screen& sc, float px, float py) {
    if (!unmapped_screen(sc) || !settled(sc)) return false;
    const Own* o = own_of(sc.screen, sc.cls);
    const OwnBox r = own_box(panes, layouts, sc, o, px, py, false);
    if (!r.any) return false;
    const float* b = r.b;
    bool out;
    wheel_touch::Ring ring;
    const bool wheel = sc.cls == layout::kClsWheel;
    if (wheel) out = wheel_touch::ring(panes, &ring) && !r.on_pane && std::hypot(px - ring.cx, py - ring.cy) > ring.radius + ring.slot;
    else out = px < b[0] || px > b[2] || py < b[1] || py > b[3];
    if (os.logged_screen != sc.screen || os.logged_cls != sc.cls || os.logged_since != sc.since) {
        os.logged_screen = sc.screen;
        os.logged_cls = sc.cls;
        os.logged_since = sc.since;
        if (wheel)
            NXLOG_I(kTag, "touch map: unmapped outside (cls 0x%x, ring %.0f,%.0f radius %.0f slot %.0f, B prompt %s)", sc.cls, ring.cx,
                    ring.cy, ring.radius, ring.slot, r.b_prompt ? "yes" : "no");
        else
            NXLOG_I(kTag, "touch map: unmapped outside (cls 0x%x, box %.0f,%.0f..%.0f,%.0f, B prompt %s, %s before set)", sc.cls, b[0], b[1],
                    b[2], b[3], r.b_prompt ? "yes" : "no", o && o->before ? "with a" : "no");
    }
    return out && (wheel || r.b_prompt);   // a wheel always closes on B, with or without a drawn B prompt
}

}  // namespace

void remember() {
    Kind kind;
    bool live;
    Screen sc;
    {
        std::lock_guard<std::mutex> lock(g.m);
        kind = g.screen.kind;
        live = g.snap.player_live;
        sc = g.screen;
    }
    track_own(kind, sc.screen, sc.cls, sc.since);
    log_own_box(sc);
    const bool held_hidden = touch_mode::visuals();   // mode 2 holds the list hidden: no tap lands on it
    if (!live || held_hidden) {
        rc.frames.clear();
        rc.acts.clear();
    }
    if (held_hidden) return;
    const auto now = std::chrono::steady_clock::now();
    if (kind != Kind::None) {
        rc.last_kind = kind;
        return;
    }
    if (rc.last_kind != Kind::None) rc.world_since = now;
    rc.last_kind = Kind::None;
    const menu_picture::Picture& s = menu_picture::picture();
    const int age = menu_picture::age_ms();
    if (!live || !g_list_shown.load(std::memory_order_relaxed) || age < 0 || age > kPictureMaxMs || s.at == rc.kept_at) return;
    rc.kept_at = s.at;
    const Guides guides;
    uint64_t widget = 0;
    for (const Pane& p : s.panes) {
        const Guide* gd = name_hash(p.name) == layout::kNameFrame ? guides.of(p, s.layouts) : nullptr;
        if (gd && guides.act(*gd) == Act::BtnPlus) { widget = gd->widget; break; }
    }
    if (!widget) return;
    rc.widget = widget;
    rc.frames.clear();
    rc.acts.clear();
    for (const Pane& p : s.panes) {
        const Guide* gd = name_hash(p.name) == layout::kNameFrame ? guides.of(p, s.layouts) : nullptr;
        // never an A prompt: a recalled A would skip a_on_prompt's guard (an item in hand, a stale fill), and the list's own buttons
        // (the world's other key guide prompts, on X, ZL, the right stick and +) are not A
        if (!gd || gd->widget != widget || guides.act(*gd) == Act::None || guides.act(*gd) == Act::BtnA) continue;
        rc.frames.push_back(p);
        rc.acts.push_back(guides.act(*gd));
    }
    rc.seen = now;
}

void set_prompt_list_shown(bool shown) { g_list_shown.store(shown, std::memory_order_relaxed); }

void install(uint64_t base) {
    g.base = base;
    {
        std::lock_guard<std::mutex> lock(g.m);
        g.screen = {};
        g.snap = {};
        for (Guide& gd : g.guides) gd = {};
        for (WidgetPass& w : g.passes) w = {};
        g.full = false;
    }
    key_guide::add({.name = "touch_map", .part_filled = &part_filled});
}

void tick(::Ctx* c, uint64_t base, bool player_live) {
    g.ticks.fetch_add(1, std::memory_order_relaxed);
    const screens::Top top = screens::top(base, 0);
    Snapshot sn;
    sn.top = top;
    sn.player_live = player_live;
    sn.hud_slot = select::hud_slot(base);
    for (; sn.n_sels < Snapshot::kSelectors; ++sn.n_sels) {
        const uint64_t sel = screens::selector(top.screen, sn.n_sels);
        if (!sel) break;
        sn.sels[sn.n_sels] = {sel, screens::selected(sel), screens::count(sel)};
    }
    sn.input_off = screens::input_off(sn.sels[0].ptr);
    if (top.kind == Kind::Bag && ok(top.screen + layout::kBagState, 4)) sn.bag_state = rd<int32_t>(top.screen + layout::kBagState);
    Screen sc;
    sc.kind = top.kind;
    sc.cls = top.cls;
    sc.screen = top.screen;
    sc.lower_header = header_kind(screens::top(base, 0, 1).kind);
    if (top.kind == Kind::PcTop && sn.n_sels > 2) {
        sc.pc_cols[0] = sn.sels[1].count;
        sc.pc_cols[1] = sn.sels[2].count;
    }
    if (top.kind == Kind::Bag && ok(top.screen, layout::kBagHandyLast + 4)) {
        sc.grid_first = rd<int32_t>(top.screen + layout::kBagGridFirst);
        sc.grid_last = rd<int32_t>(top.screen + layout::kBagGridLast);
        sc.handy_first = rd<int32_t>(top.screen + layout::kBagHandyFirst);
        sc.handy_last = rd<int32_t>(top.screen + layout::kBagHandyLast);
#if NXRT_TESTTOOLS
        if (g.test_no_handy) sc.handy_first = sc.handy_last = -1;
#endif
        // no page selector reads -1: page 0, as the bag's own build takes it (main+0xfee98c clamps the page at 0)
        sc.page = std::max(0, screens::selected(screens::selector(top.screen, 1)));
        sc.bag_state = sn.bag_state;
    } else if ((sc.list = select::shown_list(c, base, top, &sc.list_kind))) {
        const uint64_t sel = screens::selector(sc.list, 0);
        if (!ok(sel, layout::kSelFirstRow + 4)) {
            sc.list = 0;
            sc.list_kind = select::List::None;
        } else {
            sn.list = {sel, screens::selected(sel), screens::count(sel)};
            sn.list_kind = sc.list_kind;
            const int32_t scroll = rd<int32_t>(sel + layout::kSelScroll), row = rd<int32_t>(sel + layout::kSelFirstRow);
            // the list redraw's rule (layout::kDexRowShift), proven on the Pokedex list, taken for the other lists' cells too
            int32_t shift = 0;
            if (scroll == 3 || scroll == 12) shift = -3;
            else if (const uint64_t at = base + layout::kDexRowShift + 4 * static_cast<uint64_t>(scroll); scroll >= 0 && scroll < 12 && ok(at, 4))
                shift = rd<int32_t>(at);
            const int first = row + shift;
            sc.list_count = sn.list.count;
            sc.list_cols = std::max(1, screens::columns(sel));
            sc.list_rows = rd<int32_t>(sel + layout::kSelRows);
            sc.list_first = first >= 0 && !screens::input_off(sel) ? first * sc.list_cols : -1;
            sc.list_top = !screens::input_off(sel) ? row : -1;
            sn.list_first_row = row;
            sn.list_input_off = screens::input_off(sel);
            sn.list_cols = sc.list_cols;
            sn.list_rows = sc.list_rows;
            if (sc.list_kind == select::List::Dex) sc.tabs = sn.n_sels > 0 ? sn.sels[0].count : -1;
            static int last_first = -2, last_scroll = -1;
            if (sc.list_first != last_first || scroll != last_scroll)
                NXLOG_D(kTag, "touch map: %s list first row %d scroll %d -> cell 0 = entry %d (selected %d of %d)",
                        select::list_name(sc.list_kind), row, scroll, sc.list_first, sn.list.selected, sn.list.count);
            last_first = sc.list_first;
            last_scroll = scroll;
        }
    } else if (top.kind == Kind::Talk) {
        const uint64_t w = guest::call(c, base + layout::kTalkChoices, top.screen, 0, 0, 0, 0, guest::scratch(c));
        const int32_t shown = ok(w, layout::kWidgetShown + 4) ? rd<int32_t>(w + layout::kWidgetShown) : 0;
        sc.choices = shown == layout::kWidgetShowing || shown == layout::kWidgetStateShown ? std::max(0, screens::count(screens::selector(w, 0))) : 0;
        static int last_choices = -1;
        if (sc.choices != last_choices) {   // on a change only (a tick per frame)
            NXLOG_I(kTag, "touch: talk choices: count %d (widget state %d)", sc.choices, shown);
            if (sc.choices > layout::kChoiceParts) NXLOG_W(kTag, "touch: talk choices: count %d is past the layout's %d parts: no row takes a tap", sc.choices, layout::kChoiceParts);
        }
        last_choices = sc.choices;
    }
    std::lock_guard<std::mutex> lock(g.m);
    if (top.screen != g.top_screen || top.cls != g.top_cls) {
        g.top_screen = top.screen;
        g.top_cls = top.cls;
        g.top_since = std::chrono::steady_clock::now();
    }
    sc.since = g.top_since;
    g.screen = sc;
    g.snap = sn;
}

Snapshot snapshot() {
    std::lock_guard<std::mutex> lock(g.m);
    return g.snap;
}


Where at(float u, float v, float aspect) {
    Screen sc;
    {
        std::lock_guard<std::mutex> lock(g.m);
        sc = g.screen;
    }
    float px, py;
    menu_picture::to_canvas(u, v, aspect, &px, &py);
    Where w;
    w.target.screen = sc.kind;
    // No picture of this screen yet (the first scan after a change), or none lately: no prompt, and Nothing, never Outside.
    const int age = menu_picture::age_ms();
    const bool current = age >= 0 && age <= kPictureMaxMs;
    const std::vector<Pane>& panes = menu_picture::picture().panes;
    if (current && prompt_at(panes, menu_picture::picture().layouts, px, py, &w)) return w;
    if (current && handy_toggle_at(panes, sc, px, py, &w)) return w;
    if (current && sc.kind == Kind::None && (move_wheel_at(panes, px, py, &w) || cross_at(panes, px, py, &w))) return w;
    // Photo mode: its round buttons; anywhere else is the camera (input/pkp_touch_photo.h), Nothing here.
    if (sc.kind == Kind::Photo) {
        if (current) photo_button_at(panes, px, py, &w);
        return w;
    }
    // The title waits for A (its one action; a press there loads the save), anywhere but on its prompts.
    if (sc.kind == Kind::Title) { w.dialog = true; return w; }
    // Tips, the Habitat Dex (the Pokedex's screen with no list shown): no entry pane rule proven (Tips: its tabs are a selector, the
    // topic list a child widget); every other kind not listed has none.
    // Unmapped needs no picture: it is the answer from the first frame on; the entry under the point only from a current one. The
    // header's L / R parts are page buttons there too, from a current picture of this screen.
    if (unmapped_kind(sc)) {
        if (current && (page_button_at(panes, sc, px, py, &w) || input_button_at(panes, sc, px, py, &w))) return w;
        const Pane* p = current ? list_entry_at(panes, px, py) : nullptr;
        if (!p && current) {
            const Guides guides;
            const auto& layouts = menu_picture::picture().layouts;
            // the Pokedex's screen with no list (Habitat Dex, an entry's detail) has real panels, as before it was a kind of its own
            const Kind panels = sc.kind == Kind::Dex ? Kind::Other : sc.kind;
            const bool in = in_panel(panes, layouts, guides, panels, px, py);
            if (!in && thumb_at(panes, layouts, guides, sc, px, py, &w)) return w;
            // mode 2: inside the common window the page buttons grow too, up to the tab label
            if (in && window_kind(panels) && touch_mode::visuals() && thumb_at(panes, layouts, guides, sc, px, py, &w, true)) return w;
            if (unmapped_outside(panes, layouts, sc, px, py)) {
                w.hit = Hit::Outside;
                return w;
            }
        }
        w.hit = Hit::Unmapped;
        if (p) set_pane(&w, *p);
        return w;
    }
    if (!current) {
        if (sc.kind == Kind::None) recall_at(px, py, &w);
        return w;
    }
    // The talk window with no choice box shown: no panel, no entry (Nothing). It is a text waiting for A only while its advance arrow
    // (layout::kHeadTalkArrow) is drawn: a question's choice widget reads hidden (state 0) for its first 180 to 320 ms (a quit
    // question, a travel question), and a question box never draws the arrow, so no A can pick its default choice.
    if (sc.kind == Kind::Talk && sc.choices <= 0) {
        w.dialog = std::any_of(panes.begin(), panes.end(), [](const Pane& p) { return head_is(p.name, layout::kHeadTalkArrow); });
        return w;
    }
    // The first scan after the stack changed can still show the screen before (the new one draws a frame later): the bag and the main
    // menu count only once their own layout is in the picture, else an opening bag could read a tap on the world as outside.
    const uint32_t own = sc.kind == Kind::Bag ? layout::kLayBagGrid : sc.kind == Kind::MainMenu ? layout::kLayMainMenu : 0;
    if (own && std::none_of(panes.begin(), panes.end(), [own](const Pane& p) { return p.lay_id == own; })) return w;
    // The world's first pictures after the bag closed still hold the bag's close animation, and its handy bag row has the HUD
    // pouch's layout id: no world entry while the bag grid is in the picture (a tap must never pick another entry than the touched).
    const bool closing_bag = sc.kind == Kind::None &&
                             std::any_of(panes.begin(), panes.end(), [](const Pane& p) { return p.lay_id == layout::kLayBagGrid; });
    if (sc.kind == Kind::PcTop && pc_panel(panes)) {   // its own Close prompt resolved above; B beside the window as before
        w.hit = in_window(px, py) ? Hit::Nothing : Hit::Outside;
        return w;
    }
    const Pane* window = sc.kind == Kind::Talk ? choice_window(panes) : nullptr;
    if (sc.kind == Kind::Talk) {   // on a change only (each landing, lift and re-resolve calls this): the choice window, then the part
        // under the finger and what it maps to
        static Pane last_window{};
        static int last_count = -1, last_part = -1, last_index = -2;
        const Pane cur = window ? *window : Pane{};
        if (sc.choices != last_count || cur.x0 != last_window.x0 || cur.y0 != last_window.y0 || cur.x1 != last_window.x1 || cur.y1 != last_window.y1) {
            if (window)
                NXLOG_I(kTag, "touch map: talk tap at %.0f,%.0f: window %.0f,%.0f..%.0f,%.0f, count %d", px, py, window->x0, window->y0, window->x1,
                        window->y1, sc.choices);
            else
                NXLOG_I(kTag, "touch map: talk tap at %.0f,%.0f: no choice window in the picture, count %d", px, py, sc.choices);
            last_count = sc.choices;
            last_window = cur;
            last_part = -1;
        }
        for (const Pane& p : panes) {
            const int part = choice_part(p);
            const Pane r = hit_rect(p, window);
            if (part < 0 || !r.contains(px, py)) continue;
            const int index = choice_index(part, sc.choices);
            if (part != last_part || index != last_index)
                NXLOG_I(kTag, "touch map: choice part %d rect %.0f,%.0f..%.0f,%.0f, count %d -> index %d (%s)", part, r.x0, r.y0, r.x1, r.y1,
                        sc.choices, index, index >= 0 ? "taken" : "refused: the box does not show it");
            last_part = part;
            last_index = index;
        }
    }
    // Of the entries under the point, the one whose centre is nearest (neighbouring parts overlap).
    float best_d = 1e9f;
    const Pane* best = nullptr;
    for (const Pane& p : panes) {
        if (closing_bag) break;
        select::Target t{};
        const Pane r = hit_rect(p, window);
        if (!r.contains(px, py) || !entry_of(p, panes, sc, &t)) continue;
        const float d = std::hypot(r.cx() - px, r.cy() - py);
        if (d >= best_d) continue;
        best_d = d;
        best = &p;
        w.hit = Hit::Entry;
        w.target = t;
        set_pane(&w, r);
    }
    if (best) set_entry_shape(&w, *best);
    if (best && sc.kind == Kind::Settings) {
        w.value_steps = settings_steps(panes, *best, px, &w.on_values);
        constexpr float kBarSlack = 15.f, kArrowReach = 70.f;   // canvas px beside the bar: its rounded end, then the row's arrow (19..59)
        const Bar b = bar_of(panes, best->lay);
        if (b.knob >= 0.f && (px < b.x0 - kBarSlack || px > b.x1 + kBarSlack)) {   // an arrow: one step
            if (px >= b.x0 - kArrowReach && px <= b.x1 + kArrowReach) w.value_steps = px < b.x0 ? -1 : 1;
        } else if (b.knob >= 0.f) {
            w.slider = std::clamp((px - b.x0) / (b.x1 - b.x0), 0.f, 1.f);
            constexpr float kKnobGrab = 40.f;   // canvas px either side of the 20 px knob: a thumb's grab
            w.knob = std::fabs(px - (b.x0 + b.knob * (b.x1 - b.x0))) <= kKnobGrab;
            w.row_layout = menu_picture::picture().layouts[static_cast<size_t>(best->lay)].ptr;
        }
    }
    if (w.hit == Hit::Entry || page_button_at(panes, sc, px, py, &w)) return w;
    if (sc.kind == Kind::Talk) {   // no grown margins on a choice box: a tap beside it is Outside (B), never a prompt
        w.hit = !window || window->contains(px, py) ? Hit::Nothing : Hit::Outside;
        return w;
    }
    const Guides guides;
    const auto& layouts = menu_picture::picture().layouts;
    const bool inside = in_panel(panes, layouts, guides, sc.kind, px, py);
    // The world has no panel that a margin could take from: the HUD pouch's slots are entries (looked at above) and its layout's
    // frame (190..1730 x 842..1046) covers the prompt list's right half. No grown margin while the closing bag's panes are in
    // the picture: its entries were not looked at, the HUD pouch's slots neither.
    const bool margins = sc.kind == Kind::None || !inside;
    if (margins && !closing_bag && thumb_at(panes, layouts, guides, sc, px, py, &w)) return w;
    if (inside && window_kind(sc.kind) && touch_mode::visuals() && thumb_at(panes, layouts, guides, sc, px, py, &w, true)) return w;
    if (sc.kind == Kind::None && recall_at(px, py, &w)) return w;
    w.hit = inside ? Hit::Nothing : Hit::Outside;
    return w;
}

bool shows_lr() {
    Screen sc;
    {
        std::lock_guard<std::mutex> lock(g.m);
        sc = g.screen;
    }
    const int age = menu_picture::age_ms();
    if (sc.kind == Kind::None || age < 0 || age > kPictureMaxMs) return false;
    const std::vector<Pane>& panes = menu_picture::picture().panes;
    return std::any_of(panes.begin(), panes.end(), [&sc](const Pane& p) { return page_button(p, sc) != Act::None; });
}

int box_panel_at(float u, float v, float aspect) {
    Screen sc;
    {
        std::lock_guard<std::mutex> lock(g.m);
        sc = g.screen;
    }
    const int age = menu_picture::age_ms();
    if (sc.kind != Kind::Bag || sc.grid_first != layout::kBoxPageSlots || age < 0 || age > kPictureMaxMs || !paged_box(menu_picture::picture().panes, sc.screen))
        return 0;
    float px, py;
    menu_picture::to_canvas(u, v, aspect, &px, &py);
    for (const Pane& p : menu_picture::picture().panes) {
        if (!p.contains(px, py)) continue;
        if (p.lay_id == layout::kLayBoxGrid) return 1;
        if (p.lay_id == layout::kLayBagGrid || p.lay_id == layout::kLayHandyRow) return 2;
    }
    return 0;
}


bool world_rect(WorldPart part, float r[4]) {
    const int age = menu_picture::age_ms();
    if (age < 0 || age > kPictureMaxMs) return false;
    bool any = false;
    for (const Pane& p : menu_picture::picture().panes) {
        bool in = false;
        switch (part) {
            case WorldPart::Bubble: in = p.lay_id == layout::kLayBubbleCross && name_hash(p.name) == layout::kNameFrame; break;
            case WorldPart::MoveHud: in = p.lay_id == layout::kLayMoveHud && name_hash(p.name) == layout::kNameMoveCentre; break;
            case WorldPart::Pouch: in = p.lay_id == layout::kLayHandyRow && part_number(p.name, layout::kStemItemSlot) >= 0; break;
        }
        if (!in) continue;
        r[0] = any ? std::min(r[0], p.x0) : p.x0;
        r[1] = any ? std::min(r[1], p.y0) : p.y0;
        r[2] = any ? std::max(r[2], p.x1) : p.x1;
        r[3] = any ? std::max(r[3], p.y1) : p.y1;
        any = true;
    }
    return any;
}

#if NXRT_TESTTOOLS
size_t prompt_rects(float (*out)[4], size_t max) {
    const int age = menu_picture::age_ms();
    if (age < 0 || age > kPictureMaxMs) return 0;
    const menu_picture::Picture& s = menu_picture::picture();
    const Guides guides;
    size_t n = 0;
    for (const Pane& p : s.panes) {
        if (n == max || name_hash(p.name) != layout::kNameFrame || !guides.of(p, s.layouts)) continue;
        out[n][0] = p.x0; out[n][1] = p.y0; out[n][2] = p.x1; out[n][3] = p.y1;
        ++n;
    }
    return n;
}

void set_test_no_handy(bool on) { g.test_no_handy = on; }

void set_test_tables(size_t guides, size_t widgets) {
    std::lock_guard<std::mutex> lock(g.m);
    g.guides_cap = std::clamp<size_t>(guides, 1, kGuides);
    g.widgets_cap = std::clamp<size_t>(widgets, 1, kWidgets);
    for (Guide& gd : g.guides) gd = {};
    for (WidgetPass& w : g.passes) w = {};
    g.full = false;
}
#endif


const char* hit_name(Hit h) {
    switch (h) {
        case Hit::Nothing: return "Nothing";
        case Hit::Entry: return "Entry";
        case Hit::Prompt: return "Prompt";
        case Hit::PageButton: return "PageButton";
        case Hit::Outside: return "Outside";
        case Hit::Unmapped: return "Unmapped";
    }
    return "?";
}

}  // namespace nxrt::games::pkp::touch_map
