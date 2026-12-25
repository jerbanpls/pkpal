// SPDX-License-Identifier: GPL-3.0-or-later
// Game layer, native touch: gestures on menus (pkp_menu_touch.h). One finger at a time: the first one down is followed until it
// lifts, others are ignored. Where it landed is resolved once, at landing (ui/pkp_touch_map.h: the picture the player saw).
//   tap (up within kTapNs and kTapSlop of where it landed):
//     Entry, item slot (bag grid, handy bag row, world HUD pouch) or Pokedex cell: the game's selection already on it -> A (HUD
//                                   pouch: ZL, the take-out prompt), else select it only (the slot's other actions stay on their prompts)
//     Entry, any other family (main menu, choices, Requests, DLC): select, then A once the select reads back (Done); a Pokedex
//                                   category tab: select only
//     Prompt, PageButton            its button (a prompt whose button is not known: nothing; a key guide client's own prompt: the
//                                   client's click, key_guide::click); through a grown thumb margin only
//                                   when down for at least touch_map::kMinTapNs
//     Outside (a menu, not the world) B (on an unmapped screen in mode 2: only beside a screen that draws its own B prompt,
//                                   touch_map unmapped_outside)
//     Nothing                       nothing, except on a text or the title waiting for A (touch_map Where::dialog, at landing and
//                                   at lift): A
//     Unmapped                      mode 2: a wheel slot (emote / move wheel): the stick toward it, then A (ui/pkp_wheel_touch.h); else the
//                                   cursor walk to the list entry under the finger, then A (ui/pkp_menu_walk.h); no entry: nothing
//                                   (no blind B: only the B prompt goes back there; prompts on unmapped screens resolve as Prompt)
//   horizontal swipe (>= kSwipe, at least twice as wide as tall) on a screen showing L / R: right -> L, left -> R
//   vertical drag that landed on an unmapped screen (kind Other, not a wheel, not a picker), mode 2: it steps the screen's cursor
//     while the finger keeps dragging, one d-pad down / up per kMmPerStep of travel (a drag up steps down, as the lists scroll), paced
//     (ui/pkp_menu_scroll.h, pulses), no inertia, nothing pressed at the lift (unmapped_scroll)
//   any other drag that landed on an unmapped screen (a horizontal one), mode 2: one d-pad step its way (swipe-to-step)
//   vertical drag on the amount picker, mode 2: d-pad up / down steps by the travel (picker_drag)
//   hold kHoldNs on a bag slot without moving: select it, then X (Swap: the item is picked up), and while it is carried the game's
//     carried stack is drawn under the finger (ui/pkp_touch_drag.h); lifted over a bag slot: select it,
//     then X (dropped there); lifted elsewhere: B (the carry is cancelled, the item goes back). The drop waits for the bag to read
//     "item carried" (select is proven in that state and during the page slide, ui/pkp_select.cpp).
//   hold on a prompt that asks for one (Where::hold: Hold to Sort, pull, part ways ...): its button is down from kTapNs until the finger
//     lifts, slides off or the screen changes, as a pad's would be. A tap on Hold to Sort that no key guide client takes presses
//     nothing and shows "Hold to sort" (its button's own tap is Swap)
//   Drop guard, mode 2 only (a Prompt with Where::action layout::kActionDrop: it drops the whole stack): a tap presses nothing
//     and shows "Hold to drop" (notices, 1.5 s); a finger kept on it, within kTapSlop, for kDropHoldNs presses its button once and
//     its lift presses nothing; a lift before, a slide off or a cancel presses nothing. The hold's arc: feedback::hold.
// A press only follows a select that read back as asked (select::poll Done for that step's own ticket); Refused presses nothing.
// Every tap drops the steps not run yet: a select still pending is cancelled and a walk under way stopped; they press nothing. A
// finger whose screen (pointer and kind) is no longer on top when it lifts, or whose screen's selector 0 took input when it landed and
// takes none now (a page opened inside the screen: the Requests detail), presses nothing: it landed on another picture's entry,
// prompt or outside. A canceled finger (play::Finger::canceled: a focus loss, an overlay, the system's cancel) is never a tap, a
// swipe or a drop: it presses nothing, except B for a carry under way (the item goes back); reset (a screen change, a touch mode swap)
// ends a carry under way the same way.
// Press feedback (ui/pkp_touch_feedback.h): the highlight and haptic 1 when the followed finger lands, its fade at the lift or a reset,
// haptic 2 when a drop on a slot is pressed.
// Logs under "touch": "menu touch: tap ...", "menu touch: pulse <act> (<why>)", "menu touch: <step> refused / gave up",
// "menu touch: hint: hold to drop" (a tap on Drop).
#include "ui/pkp_menu_touch.h"
#include "core/pkp_layout.h"
#include "input/pkp_touch_controls.h"
#include "input/pkp_touch_mode.h"
#include "ui/pkp_key_guide.h"
#include "ui/pkp_menu_picture.h"
#include "ui/pkp_menu_scroll.h"
#include "ui/pkp_menu_walk.h"
#include "ui/pkp_options.h"
#include "ui/pkp_screens.h"
#include "ui/pkp_select.h"
#include "ui/pkp_touch_drag.h"
#include "ui/pkp_touch_feedback.h"
#include "ui/pkp_touch_map.h"
#include "ui/pkp_wheel_touch.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <deque>

#include "nxrt/log.h"
#include "nxrt/notices.h"

namespace nxrt::games::pkp::menu_touch {
namespace {

using play::Act;
using screens::Kind;
using touch_map::Hit;

constexpr const char* kTag = "touch";
constexpr uint64_t kMs = 1000000;
using touch_map::kTapNs;
using touch_map::kTapSlop;
constexpr uint64_t kHoldNs = 400 * kMs;
constexpr uint64_t kDropHoldNs = 600 * kMs;   // the Drop guard's hold
constexpr uint64_t kCarryWaitNs = 1000 * kMs;   // a drop waits this long for the pick-up to show as "item carried", then gives up
// After the drop's X the bag still draws the carried stack for a frame or two at the cursor's old place (the pick-up slot; a phone run's
// frames 2026-12-01): the stack stays pinned at the lift point until the bag no longer reads "item carried", at most this long.
constexpr uint64_t kDropPinNs = 300 * kMs;
constexpr float kSwipe = 0.15f;   // picture heights
constexpr float kMmPerStep = 9.f;      // an unmapped screen's drag: a d-pad step per this much finger travel (mm)
constexpr float kPickerStep = 0.05f;   // picture heights of vertical travel per amount picker step (about 3 mm on a phone)
constexpr uint64_t kPulseGapNs = 160 * kMs;   // paced pulses (a Settings value, an entry page's tab): a pulse, its release, the game's step
constexpr uint64_t kPacedWaitNs = 1500 * kMs;
// A list still slides this long after its first row changed (and the kept picture is a frame or two behind the tick): a tap within it
// is a tap on a moving list.
constexpr uint64_t kMovingNs = 250 * kMs;
// The bag's page change: its state reads "page slide" a tick or two after the L / R and for about 0.55 s (a phone probe 2026-12-01); a
// tap landing in that time is resolved again once the page rests and a picture after that is kept (kRestPicture later).
constexpr uint64_t kPageSettleNs = 150 * kMs;
constexpr auto kRestPicture = std::chrono::milliseconds(60);
constexpr uint64_t kPanelGapNs = 900 * kMs;   // a big box: from the cursor's move into the other panel to its L / R (0.35 s was too soon, 0.8 s took, a phone at 11 fps)
constexpr auto kKnobWait = std::chrono::milliseconds(150);   // a slider's first press: the picture of its knob's move is this late at least
constexpr float kKnobNear = 0.01f;                           // a slider touched where its knob is: nothing to move

// One step: a select and, once it is Done, its button; or a button alone (select false). `carried`: not started before the bag
// reads "item carried".
struct Step {
    bool select = false;
    select::Target target{};
    Act then = Act::None;
    bool carried = false;
    const char* what = "";
    bool paced = false;   // a button alone, at least kPulseGapNs (gap_ns when set) after the step before it ended
    uint64_t gap_ns = 0;
    bool page_press = false;   // a big box's delayed L / R into the other panel: only while the bag is on top; stamps page_ns
    float knob = -1.f;    // a Settings slider: move its knob to this place of the bar (0..1), row: the row's layout instance
    uint64_t row = 0;
    bool resolve = false; // a tap that landed while the bag's page changed: resolved again at its landing point once the page rests
    float u = 0, v = 0, aspect = 0;   // resolve: that tap's landing point (the finger's own, never a later finger's)
    int page = -1;        // drop: the bag page shown at the pick-up (a pad L / R meanwhile shows another page's stack at that index)
    bool drop = false;    // after a carry ended outside the window: the stack's own slot, then the bag's Drop where a Drop is drawn
};

struct State {
    bool active = false, held = false;  // a finger is followed; it was held on a bag slot (the pick-up is under way)
    Act keep = Act::None;               // the hold prompt's button a finger holds down now (held())
    bool drop = false, drop_over = false;   // it landed on Drop (the guard); its hold is over (pressed, or the finger slid off)
    uint64_t id = 0, down_ns = 0;
    float u0 = 0, v0 = 0, u = 0, v = 0, aspect = 16.f / 9.f;
    touch_map::Where at;                // what it landed on
    screens::Top screen{};              // the top screen when it landed (pointer and kind)
    bool input_off = false;             // its selector 0 took no input when it landed
    std::deque<Step> steps;
    uint32_t ticket = 0;                // the head step's select, asked and not finished
    uint64_t wait_since = 0;            // the head step waits for the carry since then
    uint64_t step_ns = 0;               // when the last step ended (paced steps wait kPulseGapNs from it)
    uint64_t pin_until = 0;             // the dropped stack stays at the lift point until the bag puts it down, at most till then
    int knob_phase = 0;                 // the head knob step: 0 read the knob and press once, 1 wait for the picture of its move
    float knob_prev = 0;
    std::chrono::steady_clock::time_point knob_at{};
    touch_map::Scroll scroll;           // the list a vertical drag from the landing point scrolls (ok false: none)
    touch_map::Snapshot snap_at_landing;
    bool scrolling = false;             // the finger scrolls it (menu_scroll), no tap, swipe or hold at its lift
    bool moving = false;                // it landed on a moving list (a fling, or within kMovingNs of a first row change)
    int last_row = -1;                  // the shown list's first row in view, and when it last changed
    select::List last_list = select::List::None;
    uint64_t row_changed_ns = 0;
    uint64_t page_ns = 0;               // when a page button press (a swipe's or a tap's) was last sent on the bag
    std::chrono::steady_clock::time_point rest_at{};   // a deferred step: when the bag was first seen at rest (0: not yet)
    int held_page = -1;                 // the bag page shown when the held stack was picked up
    int auto_index = -1;                // the bag index a page press put the cursor on by itself (page_into_panel), until the next tap
    bool stepping = false;              // the finger steps the amount picker (picker_drag), no tap or swipe at its lift
    // the last B a tap outside pressed, and what the screen read then (outside_check): 0 ns when none is watched
    uint64_t outside_ns = 0;
    touch_map::Snapshot outside_snap;
    float step_v = 0;                   // where it last stepped (picture v)
};
State g;

// "Entry <family>" for an entry, else the hit's name (the log of a tap or drop).
struct HitDesc {
    char s[32];
    explicit HitDesc(const touch_map::Where& w) {
        if (w.hit == Hit::Entry) std::snprintf(s, sizeof s, "Entry %s", select::family_name(w.target.family));
        else std::snprintf(s, sizeof s, "%s", touch_map::hit_name(w.hit));
    }
};

bool bag_slot(const touch_map::Where& w) {
    return w.hit == Hit::Entry && w.target.family == select::Family::Selector && w.target.screen == Kind::Bag;
}
bool dex_cell(const touch_map::Where& w) { return w.hit == Hit::Entry && w.target.screen == Kind::Dex && w.target.selector == 0; }
bool item_slot(const touch_map::Where& w) {
    return bag_slot(w) || dex_cell(w) || (w.hit == Hit::Entry && w.target.family == select::Family::HudPouch);
}

// An entry of a child list a finger scrolls (select::shown_list's selector 0: the Pokedex list, Habitat Dex, Tips, Settings, Daily
// challenges, the Shop, the PC's items).
bool list_entry(const touch_map::Where& w) {
    return w.hit == Hit::Entry && w.target.selector == 0 && w.target.family == select::Family::Selector &&
           (w.target.screen == Kind::Dex || w.target.screen == Kind::Tips || w.target.screen == Kind::Settings || w.target.screen == Kind::Challenges ||
            w.target.screen == Kind::Shop || w.target.screen == Kind::PcItems);
}

bool carrying(const touch_map::Snapshot& s) {
    return s.top.kind == Kind::Bag && s.bag_state == layout::kBagCarrying;
}

// The game's own selection for an item slot's family on its screen (the bag: selector 0; the HUD pouch: the selected handy bag
// slot), -1 when that screen is not on top.
int selected_slot(const touch_map::Snapshot& s, const select::Target& t) {
    if (s.top.kind != t.screen) return -1;
    if (t.screen == Kind::Dex || t.screen == Kind::Tips || t.screen == Kind::Settings || t.screen == Kind::Challenges ||
        t.screen == Kind::Shop || t.screen == Kind::PcItems)   // the list's cursor, the tabs
        return t.selector == 0 ? s.list.selected : t.selector == 1 ? s.sels[0].selected : -1;
    return t.family == select::Family::HudPouch ? s.hud_slot : s.n_sels > t.selector ? s.sels[t.selector].selected : -1;
}

void pulse(play::GameHost* host, Act a, const char* why) {
    host->pulse(a);
    NXLOG_D(kTag, "menu touch: pulse %s (%s)", play::act_info(a).name, why);
}

void drop_steps() {
    select::cancel(g.ticket);   // a select asked and not run yet is never run
    menu_walk::stop();
    wheel_touch::stop();
    g.steps.clear();
    g.ticket = 0;
    g.wait_since = 0;
    g.rest_at = {};
    g.knob_phase = 0;
}

void tap(play::GameHost* host, const touch_map::Snapshot& snap, uint64_t now, const touch_map::Where& w, bool resolved);

// A deferred step waits for the bag at rest (resolve: the page change over; drop: no item carried any more) and a picture kept after
// that; true when it may run now. Gives up after kPacedWaitNs (the steps are dropped).
bool bag_rests(const Step& s, const touch_map::Snapshot& snap, uint64_t now) {
    if (!g.wait_since) g.wait_since = now;
    const bool rest = snap.top.kind == Kind::Bag &&
                      (s.drop ? !carrying(snap) : snap.bag_state != layout::kBagPageSlide && now - g.page_ns >= kPageSettleNs);
    const auto t = std::chrono::steady_clock::now();
    if (!rest) g.rest_at = {};
    else if (g.rest_at == std::chrono::steady_clock::time_point{}) g.rest_at = t;
    if (rest && menu_picture::picture().at >= g.rest_at + kRestPicture) {
        g.wait_since = 0;
        g.rest_at = {};
        return true;
    }
    if (now - g.wait_since > kPacedWaitNs) {
        NXLOG_I(kTag, "menu touch: %s: the bag did not come to rest, nothing pressed", s.what);
        drop_steps();
    }
    return false;
}

// Runs the head steps as far as they can go this frame.
void run_steps(play::GameHost* host, const touch_map::Snapshot& snap, uint64_t now) {
    while (!g.steps.empty()) {
        const Step s = g.steps.front();
        if (g.ticket) {
            const select::Result r = select::poll(g.ticket);
            if (r == select::Result::Pending) return;
            g.ticket = 0;
            if (r == select::Result::Refused) {
                NXLOG_I(kTag, "menu touch: %s: select refused, nothing pressed", s.what);
                drop_steps();
                return;
            }
            g.steps.pop_front();
            if (s.then != Act::None) pulse(host, s.then, s.what);
            if (s.select && s.carried) {   // the one carried select step: the drop on a slot
                feedback::dropped();
                g.pin_until = now + kDropPinNs;
            }
            g.step_ns = now;
            continue;
        }
        if (s.carried && !carrying(snap)) {
            if (!g.wait_since) g.wait_since = now;
            if (now - g.wait_since < kCarryWaitNs) return;
            NXLOG_I(kTag, "menu touch: %s: no item carried, nothing pressed", s.what);
            drop_steps();
            return;
        }
        if (s.resolve || s.drop) {
            if (!bag_rests(s, snap, now)) return;
            g.steps.pop_front();
            if (s.resolve) {   // what is under the landing point now, as a tap there
                const touch_map::Where w = touch_map::at(s.u, s.v, s.aspect);
                NXLOG_D(kTag, "menu touch: the bag's page rests: the tap resolved again");
                tap(host, snap, now, w, true);
                return;
            }
            // the carry ended outside the window (B: the stack went back to its slot, the cursor still on it): the bag's own Drop for
            // it, only where the bag draws a Drop prompt (the storage box has none) and the cursor is on the stack's slot
            const int page = snap.n_sels > 1 ? std::max(0, snap.sels[1].selected) : 0;
            if (snap.sels[0].selected == s.target.index && page == s.page && touch_map::action_drawn(layout::kActionDrop, Act::BtnPlus)) {
                pulse(host, Act::BtnPlus, "dropped outside the window: Drop");
            } else {
                NXLOG_I(kTag, "menu touch: dropped outside the window: no Drop here (or the cursor or page moved), the stack stays in its slot");
            }
            g.step_ns = now;
            continue;
        }
        g.wait_since = 0;
        if (s.knob >= 0.f) {   // a slider: one press, its step size read off the knob's move, then the presses left
            const auto t = std::chrono::steady_clock::now();
            if (now - g.step_ns < kPulseGapNs) return;
            if (g.knob_phase == 1 && (t - g.knob_at < kKnobWait || menu_picture::picture().at < g.knob_at + kKnobWait)) return;
            const float f = touch_map::knob_of(s.row);
            g.steps.pop_front();
            g.step_ns = now;
            const int phase = g.knob_phase;
            g.knob_phase = 0;
            if (f < 0.f) {
                NXLOG_I(kTag, "menu touch: slider: its row is no longer drawn, nothing more pressed");
                continue;
            }
            const Act dir = s.knob > f ? Act::DpadRight : Act::DpadLeft;
            if (phase == 0) {
                if (std::fabs(s.knob - f) < kKnobNear) continue;
                pulse(host, dir, "slider, first step");
                g.knob_prev = f;
                g.knob_phase = 1;
                g.knob_at = t;
                g.steps.push_front(s);
                return;
            }
            const float d = std::fabs(f - g.knob_prev);
            if (d < 0.004f) {
                NXLOG_I(kTag, "menu touch: slider: the knob did not move (an end), nothing more pressed");
                continue;
            }
            const int n = static_cast<int>(std::lround(std::fabs(s.knob - f) / d));
            NXLOG_D(kTag, "menu touch: slider: knob %.3f -> %.3f per step, %d more to %.3f", g.knob_prev, f, n, s.knob);
            for (int i = 0; i < n; ++i) g.steps.push_front({false, {}, dir, false, "slider", true});
            continue;
        }
        if (s.select) {
            g.ticket = select::request(s.target);
            return;
        }
        // a paced press waits for the gap and for the list to take input again (an entry page's tab slides for about 250 ms and
        // ignores an L / R meanwhile); a list that takes none for kPacedWaitNs drops the presses left
        if (s.page_press && snap.top.kind != Kind::Bag) {
            NXLOG_I(kTag, "menu touch: %s: the bag is no longer on top, nothing pressed", s.what);
            drop_steps();
            return;
        }
        if (s.paced && (now - g.step_ns < (s.gap_ns ? s.gap_ns : kPulseGapNs) || snap.list_input_off)) {
            if (now - g.step_ns > kPacedWaitNs) {
                NXLOG_I(kTag, "menu touch: %s: the list takes no input, nothing more pressed", s.what);
                drop_steps();
            }
            return;
        }
        g.steps.pop_front();
        pulse(host, s.then, s.what);
        if (s.page_press) g.page_ns = now;   // the page moves from this press on (taps in kPageSettleNs are deferred)
        g.step_ns = now;
    }
}

void push_knob(float to, uint64_t row) {
    Step k{false, {}, Act::None, false, "slider"};
    k.knob = to;
    k.row = row;
    g.steps.push_back(k);
    g.knob_phase = 0;
}

// n paced presses of `a` (a Settings value's d-pad steps, an entry page's L / R)
void push_paced(Act a, int n, const char* what) {
    for (int i = 0; i < n; ++i) g.steps.push_back({false, {}, a, false, what, true});
}

// With a storage box open the game pages the panel the cursor is in (a big box's own pages, or the bag's): an L / R meant for the other
// panel (panel 1 the box, 2 the bag: its button, or a swipe that started on it) first moves the cursor into that panel (the box's first
// slot or the bag's), then presses. False: the cursor is already there (or no box): the caller presses it.
bool page_into_panel(int panel, Act a, const touch_map::Snapshot& snap) {
    const int cur = snap.sels[0].selected;
    if (panel == 0 || cur < 0 || (panel == 1) == (cur < layout::kBoxPageSlots)) return false;
    const int to = panel == 1 ? 0 : layout::kBoxPageSlots;
    g.auto_index = to;
    NXLOG_D(kTag, "menu touch: page of the %s: the cursor moves there first (index %d)", panel == 1 ? "box" : "bag", to);
    // the game hands L / R to the cursor's panel on its own frame after the move (an L / R in the same tick still paged the other
    // panel, a phone run): the press waits kPanelGapNs
    g.steps.push_back({true, {select::Family::Selector, Kind::Bag, 0, to}, Act::None, false, "cursor into the other panel"});
    Step p{false, {}, a, false, "page of the other panel", true};
    p.gap_ns = kPanelGapNs;
    p.page_press = true;
    g.steps.push_back(p);
    return true;
}

// w: what the tap is on (the landing's Where, or for `resolved` the deferred tap's landing point looked up again after the bag's page came
// to rest: never deferred twice).
void tap(play::GameHost* host, const touch_map::Snapshot& snap, uint64_t now, const touch_map::Where& w, bool resolved) {
    // a tap while a big box's delayed page press still waits: the press goes ahead, the tap is resolved once that page rests
    if (!resolved && (w.hit == Hit::Entry || w.hit == Hit::Nothing) &&
        std::any_of(g.steps.begin(), g.steps.end(), [](const Step& s) { return s.page_press; })) {
        NXLOG_D(kTag, "menu touch: tap while a page press waits: resolved once that page rests");
        Step d{false, {}, Act::None, false, "tap during a page change"};
        d.resolve = true;
        d.u = g.u0;
        d.v = g.v0;
        d.aspect = g.aspect;
        while (!g.steps.empty() && g.steps.back().resolve) g.steps.pop_back();   // one deferred tap: the latest
        g.steps.push_back(d);
        return;
    }
    drop_steps();
    // the slot a page press moved the cursor to by itself (the player never picked it): its first tap selects only, never its A
    const int auto_index = g.auto_index;
    g.auto_index = -1;
    // A tap on the bag while its page changes (it landed or lifts during the slide, or just after a page press) saw slots in motion or
    // the page before: resolved again at its landing point once the page rests.
    if (!resolved && snap.top.kind == Kind::Bag && (w.hit == Hit::Entry || w.hit == Hit::Nothing) &&
        (snap.bag_state == layout::kBagPageSlide || g.snap_at_landing.bag_state == layout::kBagPageSlide || now - g.page_ns < kPageSettleNs)) {
        NXLOG_D(kTag, "menu touch: tap on the bag while its page changes: resolved once it rests");
        Step d{false, {}, Act::None, false, "tap during a page change"};
        d.resolve = true;
        d.u = g.u0;
        d.v = g.v0;
        d.aspect = g.aspect;
        g.steps.push_back(d);
        return;
    }
    // resolved: an entry only selects (below); anything else under the point now (outside a window the slide passed, a gap) presses
    // nothing, never the B of a tap outside
    if (resolved && w.hit != Hit::Entry) {
        NXLOG_I(kTag, "menu touch: the tap resolved after the page change is on no entry, nothing pressed");
        return;
    }
    NXLOG_D(kTag, "menu touch: tap %s index %d steps %d (u %.4f v %.4f)", HitDesc(w).s, w.hit == Hit::Entry ? w.target.index : -1, w.value_steps,
            g.u0, g.v0);
    switch (w.hit) {
        case Hit::Entry:
            // a tap on a moving list (it stopped a fling, or landed just after the list's first row changed): select only, never A or a
            // value change. Its row comes from the tick's first row and the picture's row places, which disagree for a frame or so
            // around a list step (the row one away), and a tap on a moving list means "stop" there.
            // a tap resolved again after the bag's page came to rest: select only too (the cursor kept its index across the page, so the
            // slot under the finger may be the selected one: its A would take the item out)
            if ((g.moving && list_entry(w)) || (resolved && item_slot(w))) {
                NXLOG_I(kTag, "menu touch: a tap on a moving list or page: select only");
                if (selected_slot(snap, w.target) != w.target.index) g.steps.push_back({true, w.target, Act::None, false, "select (moving list)"});
                break;
            }
            if (item_slot(w)) {
                const bool pouch = w.target.family == select::Family::HudPouch;
                if (selected_slot(snap, w.target) == w.target.index && !pouch && w.target.index == auto_index && snap.top.kind == Kind::Bag)
                    NXLOG_I(kTag, "menu touch: the slot a page press put the cursor on: this first tap selects only");
                else if (selected_slot(snap, w.target) == w.target.index) pulse(host, pouch ? Act::BtnZL : Act::BtnA, "tap on the selected slot");
                else g.steps.push_back({true, w.target, Act::None, false, "slot select"});
            } else if (w.target.screen == Kind::Dex && w.target.selector == 2) {   // an entry page's tab: L / R from the tab shown
                const int d = snap.list_kind == select::List::DexPage ? w.target.index - snap.list.selected : 0;
                push_paced(d > 0 ? Act::BtnR : Act::BtnL, std::abs(d), "tab of the entry page");
            } else if (w.target.screen == Kind::Dex || w.target.screen == Kind::Tips) {   // a category tab, a Tips topic: select only
                if (selected_slot(snap, w.target) != w.target.index) g.steps.push_back({true, w.target, Act::None, false, "select"});
            } else if (w.target.screen == Kind::Settings) {
                // a value: the row, then d-pad right / left to the touched value; the row's label: select it, and on the selected row A
                // where its prompts show A (Check, Confirm; a value row has no A)
                if (w.slider >= 0.f) {
                    g.steps.push_back({true, w.target, Act::None, false, "settings row"});
                    push_knob(w.slider, w.row_layout);
                } else if (w.value_steps != 0) {
                    g.steps.push_back({true, w.target, Act::None, false, "settings row"});
                    push_paced(w.value_steps > 0 ? Act::DpadRight : Act::DpadLeft, std::abs(w.value_steps), "settings value");
                } else if (selected_slot(snap, w.target) != w.target.index) {
                    g.steps.push_back({true, w.target, Act::None, false, "settings row"});
                } else if (w.on_values && press_row_selected()) {   // a row that acts when moved: a tap on the value it shows ("Press again") is one press
                    push_paced(Act::DpadRight, 1, "press row");
                } else if (touch_map::prompt_drawn(Act::BtnA)) {
                    pulse(host, Act::BtnA, "tap on the selected row");
                }
            } else if (w.target.screen == Kind::PcTop) {   // the row, then (next tick) its column and A
                g.steps.push_back({true, {select::Family::Selector, Kind::PcTop, 0, w.target.selector - 1}, Act::None, false, "PC row"});
                g.steps.push_back({true, w.target, Act::BtnA, false, "tap on an entry, selected"});
            } else {
                g.steps.push_back({true, w.target, Act::BtnA, false, "tap on an entry, selected"});
            }
            break;
        case Hit::Prompt: {
            // a prompt a key guide client made its own (save now's Save, the bag's Hold to Sort, the title's Quit Game, craft search):
            // the client's click, as for the mouse; the recorded button is the game's own for the row it reused (Save: the + of Search)
            Act a = Act::None;
            const char* note = "";
            if (key_guide::click(w.layout, &a, &note)) {
                NXLOG_I(kTag, "menu touch: tap on %s", note);
                if (a != Act::None) pulse(host, a, "tap on a client's prompt");
                break;
            }
            if (w.hold_to_sort) {   // its button's tap is Swap: picking the item up is not what the prompt says
                notices::post("touch", "Hold to sort", 1.5);
                NXLOG_I(kTag, "menu touch: hint: hold to sort");
                break;
            }
            if (w.act != Act::None) {
                NXLOG_I(kTag, "menu touch: tap on a prompt: %s (layout 0x%llx: no key guide client took it)", play::act_info(w.act).name,
                        static_cast<unsigned long long>(w.layout));
                pulse(host, w.act, "tap on a prompt");
            } else NXLOG_I(kTag, "menu touch: a prompt whose button is not known, nothing pressed");
            break;
        }
        case Hit::PageButton:
            if (snap.top.kind == Kind::Bag) g.page_ns = now;
            if (!page_into_panel(w.box_page, w.act, snap)) pulse(host, w.act, "tap on a page button");
            break;
        case Hit::Outside:
            if (w.target.screen != Kind::None) {   // the world has no outside
                pulse(host, Act::BtnB, "tap outside the panels");
                if (touch_mode::visuals()) {   // the watch: mode 2 only
                    g.outside_ns = now;
                    g.outside_snap = snap;
                }
            }
            break;
        case Hit::Nothing:   // still a text waiting for A now, at the lift (a choice box may have begun to open since)
            if (w.dialog && touch_map::at(g.u0, g.v0, g.aspect).dialog) pulse(host, Act::BtnA, "tap on a dialog");
            else if (!w.dialog)
                NXLOG_I(kTag, "menu touch: tap on no entry inside the %s screen (top class 0x%x), nothing pressed", screens::kind_name(w.target.screen),
                        snap.top.cls);
            break;
        case Hit::Unmapped:   // mode 2: a wheel slot (no cursor to walk): the stick toward it, then A (ui/pkp_wheel_touch.h)
            if (!touch_mode::visuals() || !wheel_touch::start(w.pane)) menu_walk::start(w.pane, Act::BtnA);
            break;
    }
}

float canvas_y(float u, float v) {
    float x, y;
    menu_picture::to_canvas(u, v, g.aspect, &x, &y);
    return y;
}

// a box that ignores B (the Settings exit question on keeping changes) takes a tap outside and does nothing, which looks
// broken. No change in behaviour; kOutsideWatchNs after a tap outside pressed B, the same screen still on top with its selector 0 as
// it was (selected, count, input) is logged "menu touch: outside ignored", to find such boxes in tester logs.
constexpr uint64_t kOutsideWatchNs = 700 * kMs;
void outside_check(const touch_map::Snapshot& snap, uint64_t now) {
    if (!g.outside_ns || now - g.outside_ns < kOutsideWatchNs) return;
    const touch_map::Snapshot& was = g.outside_snap;
    g.outside_ns = 0;
    if (snap.top.screen != was.top.screen || snap.top.cls != was.top.cls || snap.input_off != was.input_off ||
        snap.sels[0].selected != was.sels[0].selected || snap.sels[0].count != was.sels[0].count)
        return;
    NXLOG_I(kTag, "menu touch: outside ignored (the screen %s cls 0x%x still on top %llu ms after the B of a tap outside, selector 0 %d of %d)",
            screens::kind_name(snap.top.kind), snap.top.cls, static_cast<unsigned long long>(kOutsideWatchNs / kMs), snap.sels[0].selected,
            snap.sels[0].count);
}

// the amount picker (layout::kClsAmountPicker) has no tap target for its + / -, and mode 2 has no pad: a
// finger dragged up or down on it (not from a prompt) steps the number, d-pad up (+) for every kPickerStep it rises from where it last
// stepped, d-pad down (-) for every kPickerStep it falls, paced as the game takes them. Mode 2 only. True while the finger steps it.
bool picker_drag(const touch_map::Snapshot& snap) {
    if (!g.stepping) {
        if (!touch_mode::visuals() || snap.top.cls != layout::kClsAmountPicker || g.at.hit == Hit::Prompt || g.at.hit == Hit::PageButton ||
            g.drop || g.held || std::fabs(g.v - g.v0) <= kTapSlop || std::fabs(g.v - g.v0) < std::fabs((g.u - g.u0) * g.aspect))
            return false;
        g.stepping = true;
        g.step_v = g.v0;
        drop_steps();
        feedback::release();
        NXLOG_I(kTag, "menu touch: a vertical drag on the amount picker: it steps the number");
    }
    if (snap.top.cls != layout::kClsAmountPicker) {   // the picker closed under the finger: no step reaches the screen below
        if (!g.steps.empty()) drop_steps();
        return true;
    }
    const int n = static_cast<int>((g.v - g.step_v) / kPickerStep);   // toward zero: a part step waits for more travel
    if (n != 0) {
        push_paced(n < 0 ? Act::DpadUp : Act::DpadDown, std::abs(n), n < 0 ? "amount picker drag up" : "amount picker drag down");
        g.step_v += static_cast<float>(n) * kPickerStep;
        NXLOG_D(kTag, "menu touch: amount picker %+d", -n);
    }
    return true;
}

// A finger that landed on an unmapped screen (kind Other, no adapter, no cursor to pick) in mode 2 whose drag may step it: not a wheel (its
// slots take a tap), the amount picker (picker_drag), a class of layout::kClsNoOutside (a step could change a value there) or a prompt.
bool unmapped_drag(const touch_map::Snapshot& snap) {
    return touch_mode::visuals() && snap.top.kind == Kind::Other && snap.top.cls != layout::kClsWheel && snap.top.cls != layout::kClsAmountPicker &&
           std::find(std::begin(layout::kClsNoOutside), std::end(layout::kClsNoOutside), snap.top.cls) == std::end(layout::kClsNoOutside) &&
           g.at.hit == Hit::Unmapped;
}

// The scroll a vertical drag on such a screen starts (menu_scroll, pulses): a row is kMmPerStep of finger travel, in canvas pixels by the
// picture's own mm scale (touch_controls::mm_per_height, set from the fingers' height_mm). Not ok when the scale is not known.
touch_map::Scroll unmapped_scroll(const touch_map::Snapshot& snap) {
    touch_map::Scroll s;
    float x, top, bottom;
    menu_picture::to_canvas(g.u0, 0.f, g.aspect, &x, &top);
    menu_picture::to_canvas(g.u0, 1.f, g.aspect, &x, &bottom);
    const float mm = touch_controls::mm_per_height();
    if (!unmapped_drag(snap) || !snap.top.cls || mm <= 1.f || bottom - top <= 1.f) return s;   // class 0: a screen still being built, not judged yet
    s.ok = s.pulses = s.no_fling = true;
    s.screen = snap.top.kind;
    s.cls = snap.top.cls;
    s.screen_ptr = snap.top.screen;
    s.pitch = kMmPerStep * (bottom - top) / mm;
    return s;
}

// up_ns: when it lifted; canceled: it did not lift (play::Finger::canceled), so it is no tap, a swipe or a drop.
void lift(play::GameHost* host, const touch_map::Snapshot& now, uint64_t up_ns, bool canceled) {
    g.active = false;
    g.keep = Act::None;
    feedback::release();
    feedback::hold_end();
    // What it landed on belongs to the screen of that moment: if another is on top now (one that a press just opened, or the same
    // kind opened again), nothing is pressed for this finger.
    if (now.top.screen != g.screen.screen || now.top.kind != g.screen.kind || (!g.input_off && now.input_off)) {
        drop_steps();   // a pick-up not run yet never runs on the new screen
        NXLOG_I(kTag, "menu touch: the screen changed since the finger landed, nothing pressed");
        return;
    }
    if (g.scrolling) {   // a scroll presses nothing; a cancel ends it where it is, a lift may fling
        if (canceled) menu_scroll::stop("canceled");
        else menu_scroll::lift(up_ns);
        return;
    }
    if (canceled ? g.stepping : picker_drag(now)) {   // the steps up to the lift point; a cancel stops the ones not run yet
        if (canceled) drop_steps();
        return;
    }
    if (canceled) {   // a carry under way is cancelled (B: the item goes back), anything else presses nothing
        if (g.held) g.steps.push_back({false, {}, Act::BtnB, true, "carry canceled"});
        NXLOG_I(kTag, "menu touch: the finger was canceled, %s", g.held ? "the carry is cancelled" : "nothing pressed");
        return;
    }
    const float dx = (g.u - g.u0) * g.aspect, dy = g.v - g.v0;
    if (g.drop) {   // the Drop guard: only the hold presses; a tap gets the hint
        if (!g.drop_over && up_ns - g.down_ns <= kTapNs && std::hypot(dx, dy) <= kTapSlop) {
            drop_steps();
            notices::post("touch", "Hold to drop", 1.5);
            NXLOG_I(kTag, "menu touch: hint: hold to drop");
        } else if (!g.drop_over && up_ns - g.down_ns >= kDropHoldNs && std::hypot(dx, dy) <= kTapSlop) {
            // held long enough, but no frame saw it down that long (a slow frame): the hold's press, at the lift
            drop_steps();
            pulse(host, g.at.act, "drop held");
        }
        return;
    }
    // a flick too quick for any frame to see it moving (landed and lifted within a frame or two): the scroll and its fling at the lift
    // (the list looked up again when it was not ready at the landing, as in follow)
    if (!g.held && !g.scroll.ok && g.at.hit != Hit::Prompt && g.at.hit != Hit::PageButton && std::hypot(dx, dy) > kTapSlop &&
        std::fabs(dy) > std::fabs(dx)) {
        g.scroll = touch_map::list_at(g.u0, g.v0, g.aspect);
        if (g.scroll.ok) g.snap_at_landing = now;
    }
    if (!g.held && g.scroll.ok && std::hypot(dx, dy) > kTapSlop && std::fabs(dy) > std::fabs(dx)) {
        drop_steps();
        menu_scroll::start(g.scroll, g.snap_at_landing, canvas_y(g.u0, g.v0), g.down_ns);
        menu_scroll::move(canvas_y(g.u, g.v), up_ns);
        menu_scroll::lift(up_ns);
        return;
    }
    if (g.held) {
        const touch_map::Where w = touch_map::at(g.u, g.v, g.aspect);
        if (bag_slot(w)) {
            g.steps.push_back({true, w.target, Act::BtnX, true, "drop on a slot"});
        } else {
            g.steps.push_back({false, {}, Act::BtnB, true, w.hit == Hit::Outside ? "drop outside the window" : "drop beside the slots"});
            if (w.hit == Hit::Outside) {   // outside every panel (never on a slot, a prompt or inside the window): Drop where the bag has one
                Step d{false, g.at.target, Act::None, false, "drop outside the window"};
                d.drop = true;
                d.page = g.held_page;
                g.steps.push_back(d);
            }
        }
        NXLOG_D(kTag, "menu touch: drop %s index %d (u %.4f v %.4f)", HitDesc(w).s, w.hit == Hit::Entry ? w.target.index : -1, g.u, g.v);
        return;
    }
    if (up_ns - g.down_ns <= kTapNs && std::hypot(dx, dy) <= kTapSlop) {
        if (g.at.grown && up_ns - g.down_ns < touch_map::kMinTapNs) {   // a phantom contact near a prompt
            NXLOG_I(kTag, "menu touch: tap on a grown margin down %.1f ms, under %llu ms: nothing pressed", (up_ns - g.down_ns) / 1e6,
                    static_cast<unsigned long long>(touch_map::kMinTapNs / 1000000));
            return;
        }
        // on the bag, a landing that read Nothing on a picture not current then (a slow frame, a page change): what is under it now
        // (only the bag: elsewhere a gap that became an entry by the lift, a popup closing mid-tap, would be select + A)
        if (g.at.hit == Hit::Nothing && !g.at.dialog && now.top.kind == Kind::Bag) {
            const touch_map::Where again = touch_map::at(g.u0, g.v0, g.aspect);
            if (again.hit != Hit::Nothing && !(again.grown && up_ns - g.down_ns < touch_map::kMinTapNs)) {
                NXLOG_D(kTag, "menu touch: the landing read Nothing, at the lift %s", touch_map::hit_name(again.hit));
                g.at = again;
            }
        }
        tap(host, now, up_ns, g.at, false);
        return;
    }
    // a drag that starts on a slider's knob: its value where the finger lifted (any other horizontal drag stays a swipe: L / R)
    if (g.at.slider >= 0.f && g.at.knob && std::fabs(dx) > std::fabs(dy)) {
        const float f = touch_map::bar_at(g.at.row_layout, g.u, g.v, g.aspect);
        drop_steps();
        if (f < 0.f) return;
        NXLOG_D(kTag, "menu touch: drag on a slider to %.3f", f);
        g.steps.push_back({true, g.at.target, Act::None, false, "settings row"});
        push_knob(f, g.at.row_layout);
        return;
    }
    if (std::fabs(dx) >= kSwipe && std::fabs(dx) >= 2.f * std::fabs(dy) && touch_map::shows_lr()) {
        drop_steps();
        const Act a = dx > 0 ? Act::BtnL : Act::BtnR;
        if (now.top.kind == Kind::Bag) g.page_ns = up_ns;
        if (!page_into_panel(touch_map::box_panel_at(g.u0, g.v0, g.aspect), a, now)) pulse(host, a, dx > 0 ? "swipe right" : "swipe left");
        return;
    }
    // on an unmapped screen (kind Other) mode 2 has no
    // pad and the touch map no cursor to pick (the catalog's cells are not in the picture), so a drag past the tap slop that landed on
    // it is one d-pad step its way (dragged right: d-pad right; the larger of the two moves), as mode 1's left-zone d-pad drag. A mostly
    // vertical one is a scroll (unmapped_scroll, above) and never gets here; this one is the horizontal drag (a slider, a value). Not on
    // a wheel, the amount picker, a class of layout::kClsNoOutside or a prompt (unmapped_drag); an L / R swipe stays L / R (above).
    if (unmapped_drag(now) && std::hypot(dx, dy) > kTapSlop) {
        drop_steps();
        const Act a = std::fabs(dx) >= std::fabs(dy) ? (dx > 0 ? Act::DpadRight : Act::DpadLeft) : (dy > 0 ? Act::DpadDown : Act::DpadUp);
        pulse(host, a, "swipe-to-step");
    }
}

void follow(play::GameHost* host, const play::Finger& f, uint64_t now, const touch_map::Snapshot& snap) {
    g.u = f.u;
    g.v = f.v;
    if (g.drop) {   // the Drop guard's hold: a slide off ends it, kDropHoldNs on the prompt presses it once
        if (g.drop_over) return;
        if (std::hypot((g.u - g.u0) * g.aspect, g.v - g.v0) > kTapSlop) {
            g.drop_over = true;
            feedback::hold_end();
            NXLOG_D(kTag, "menu touch: slid off Drop, nothing pressed");
        } else if (now - g.down_ns >= kDropHoldNs) {
            g.drop_over = true;
            feedback::hold_end();
            drop_steps();
            pulse(host, g.at.act, "drop held");
        }
        return;
    }
    if (g.at.hit == Hit::Prompt && g.at.hold && g.at.act != Act::None) {   // a prompt that asks for a hold: its button, for as long as the finger is on it
        const bool on = now - g.down_ns > kTapNs && std::hypot((g.u - g.u0) * g.aspect, g.v - g.v0) <= kTapSlop &&
                        snap.top.screen == g.screen.screen && snap.top.kind == g.screen.kind && snap.input_off == g.input_off;
        if (on && g.keep == Act::None) {
            drop_steps();
            NXLOG_I(kTag, "menu touch: a hold prompt: %s held down", play::act_info(g.at.act).name);
        }
        g.keep = on ? g.at.act : Act::None;
        if (on) return;
    }
    if (g.scrolling) {
        menu_scroll::move(canvas_y(g.u, g.v), now);
        return;
    }
    if (picker_drag(snap)) return;
    // past the tap slop, mostly vertical, landed on a list: it scrolls (a horizontal drag stays a swipe candidate, decided at the lift)
    const float dx = (g.u - g.u0) * g.aspect, dy = g.v - g.v0;
    // A finger that landed while the list was not ready (a tab change still sliding, a list just opened: no picture of it, its cursor
    // taking no input) scrolls from its landing point once the list is: asked again when it starts to move.
    if (!g.held && !g.scroll.ok && g.at.hit != Hit::Prompt && g.at.hit != Hit::PageButton && std::hypot(dx, dy) > kTapSlop &&
        std::fabs(dy) > std::fabs(dx)) {
        g.scroll = touch_map::list_at(g.u0, g.v0, g.aspect);
        if (g.scroll.ok) {
            g.snap_at_landing = snap;
            NXLOG_D(kTag, "menu touch: the list is ready now: the finger scrolls it");
        }
    }
    if (!g.held && g.scroll.ok && std::hypot(dx, dy) > kTapSlop && std::fabs(dy) > std::fabs(dx)) {
        g.scrolling = true;
        drop_steps();
        feedback::release();
        menu_scroll::start(g.scroll, g.snap_at_landing, canvas_y(g.u0, g.v0), g.down_ns);
        menu_scroll::move(canvas_y(g.u, g.v), now);
        return;
    }
    if (g.held || now - g.down_ns < kHoldNs || !bag_slot(g.at)) return;
    // a finger that landed (or holds) while a page slides was on a slot in motion: its landing slot is not the stack under it at rest
    if (g.snap_at_landing.bag_state == layout::kBagPageSlide || snap.bag_state == layout::kBagPageSlide) return;
    if (std::hypot((g.u - g.u0) * g.aspect, g.v - g.v0) > kTapSlop) return;
    g.held = true;
    g.held_page = snap.n_sels > 1 ? std::max(0, snap.sels[1].selected) : 0;
    feedback::release();   // the press is over: the item is picked up and follows the finger
    drop_steps();
    g.steps.push_back({true, g.at.target, Act::BtnX, false, "hold on a slot, picked up"});
    NXLOG_D(kTag, "menu touch: hold on bag index %d", g.at.target.index);
}

}  // namespace

void install() {
    g = State{};
    menu_walk::install();
}

void frame(play::GameHost* host, const touch_map::Snapshot& snap, const play::Finger* f, const bool* landed, size_t n, uint64_t now_ns) {
    if (snap.list_kind == g.last_list && snap.list_first_row != g.last_row && g.last_row >= 0) g.row_changed_ns = now_ns;
    g.last_row = snap.list_first_row;
    g.last_list = snap.list_kind;
    run_steps(host, snap, now_ns);
    outside_check(snap, now_ns);
    if (const Act a = menu_walk::step(); a != Act::None) pulse(host, a, "walk");
    for (size_t i = 0; i < n; ++i) {
        if (landed[i] && !g.active) {   // a new finger (also one that landed and lifted between two frames) and none followed
            // a new finger stops a fling; that finger, or one landing just after the list stepped, is a tap on a moving list
            g.moving = menu_scroll::active() || (g.row_changed_ns && now_ns - g.row_changed_ns < kMovingNs);
            // a tap deferred during a bag page change is superseded by the new finger (its own tap, if it is one, comes at its lift)
            if (!g.steps.empty() && g.steps.front().resolve) {
                NXLOG_D(kTag, "menu touch: a new finger: the deferred tap is dropped");
                drop_steps();
            }
            menu_scroll::settle("finger");
            g.active = true;
            g.held = false;
            g.keep = Act::None;
            g.scrolling = false;
            g.id = f[i].id;
            g.down_ns = f[i].down_ns;
            g.u0 = f[i].down_u;   // where it landed (it can have moved before this frame); u, v: where it is now
            g.v0 = f[i].down_v;
            g.u = f[i].u;
            g.v = f[i].v;
            g.aspect = f[i].aspect;
            g.at = touch_map::at(g.u0, g.v0, f[i].aspect);
            g.screen = snap.top;
            g.input_off = snap.input_off;
            feedback::press(g.at, snap.top, g.u0, g.v0, g.aspect);
            g.drop = touch_mode::visuals() && g.at.hit == Hit::Prompt && g.at.action == layout::kActionDrop && g.at.act != Act::None;
            g.drop_over = false;
            g.stepping = false;
            if (g.drop) feedback::hold(g.at, kDropHoldNs);
            // no scroll from a prompt or a page button (their own drags are what they were)
            g.scroll = g.at.hit == Hit::Prompt || g.at.hit == Hit::PageButton ? touch_map::Scroll{} : touch_map::list_at(g.u0, g.v0, g.aspect);
            g.snap_at_landing = snap;
            if (!g.scroll.ok) g.scroll = unmapped_scroll(snap);   // an unmapped screen: its drag steps it (pulses)
        }
        if (!g.active || f[i].id != g.id) continue;
        if (f[i].down) {
            follow(host, f[i], now_ns, snap);
        } else {
            g.u = f[i].u;
            g.v = f[i].v;
            lift(host, snap, f[i].up_ns, f[i].canceled);
        }
    }
    run_steps(host, snap, now_ns);
    menu_scroll::frame(host, snap, now_ns);
    // the carried stack under the finger, pixel by pixel, and after the lift at the lift point until the drop's steps end and the bag
    // puts it down (the bag draws it at its cursor, the pick-up slot until the drop's select runs and a frame or two after)
    if (g.held && carrying(snap) && (g.active || !g.steps.empty() || g.ticket || now_ns < g.pin_until)) {
        float x, y;
        menu_picture::to_canvas(g.u, g.v, g.aspect, &x, &y);
        touch_drag::follow(x, y);
    } else {
        touch_drag::stop();
    }
}

void reset(play::GameHost* host, const touch_map::Snapshot* snap) {
    // ponytail: the bag reads "item carried" one tick after the pick-up's X; a reset inside that tick leaves the item carried. A B
    // before the carry shows would close the bag instead, so the snapshot is the only proof.
    const bool carry = host && snap && g.held && (g.active || !g.steps.empty()) && carrying(*snap);
    g.active = false;
    g.held = false;
    g.keep = Act::None;
    g.scrolling = false;
    g.drop = false;
    menu_scroll::stop("reset");
    feedback::release();
    feedback::hold_end();
    touch_drag::stop();
    drop_steps();
    if (carry) pulse(host, Act::BtnB, "carry canceled");
}

uint64_t held() {
    return g.keep == Act::None ? 0 : 1ull << static_cast<unsigned>(g.keep);
}

}  // namespace nxrt::games::pkp::menu_touch
