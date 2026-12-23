// SPDX-License-Identifier: GPL-3.0-or-later
// Game layer: the cursor walk (pkp_menu_walk.h). Touch uses it on unmapped screens; the menu pointer uses it to highlight hovered entries.
//
// The list: the touched entry pane and every other entry ([item]) of the current picture with its layout id and name stem (the name
// without its trailing number: the parts of one list), in reading order (rows top to bottom, then left to right). The game's selection
// is read one of two ways, the first that holds:
//   selector  the top screen has selectors (ui/pkp_touch_map.h Snapshot) whose entry count is the list's size. What the walk steers by is the
//             entry the game highlights in the current pane picture (highlighted(): a cursor pane in that entry's own layout instance,
//             else a cursor pane beside exactly one entry), read only from a picture taken after the last step; it cannot be read: the
//             walk waits kNoCursorMs, then gives up. The selectors are the cross-check: only those whose index is the highlighted
//             entry's place in reading order stay candidates (the DLC items dialog has two of count 2 and only selector 1 moves; its
//             two button parts are numbered 4 / 0, right to left, so names are not the order). After a step the highlight must
//             have moved the way the step went; no move for kMaxStuck steps ends the walk. `then` is pressed only when the highlighted
//             entry is the touched one and exactly one candidate selector is left with that index: on the touched entry with two
//             selectors still agreeing, the walk steps once to the nearest other entry (the selector that moves is the one) and comes
//             back; still several after that: refused.
//             A top screen with selectors none of which has the list's size does not walk: the touched list is another screen's
//             (the DLC screen's tiles stay in the picture under its items dialog) or a child widget's (the Pokedex grid).
//   pointer   a top screen with no selector: the menu pointer's selected pane (ui/pkp_menu_pick.cpp, from its own scans while it is
//             active), and only while it is an entry of the touched list. The game draws its UI every other frame
//             at 60 fps, so a scan can miss the cursor: the walk waits up to kNoCursorMs for it, and takes the selection as on the
//             target only after kRest reads in a row.
// Each step is the d-pad toward the target (vertical first when the rows differ by more than half an entry), at most one per kStepMs
// (the pulse, its release and the game's move). The walk ends with `then`, or presses nothing when: the top screen changed, kMaxSteps
// were taken, kMaxWalkMs passed, the selection stopped moving, the selection left the list, or no cursor could be read.
// A dry run (set_dry_run, the test probe) logs the `then` it would press and presses nothing.
// Logs under "touch": "menu walk: ...".
#include "ui/pkp_menu_walk.h"
#include "ui/pkp_menu_picture.h"
#include "ui/pkp_touch_map.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <vector>

#include "nxrt/log.h"

namespace nxrt::games::pkp::menu_walk {
namespace {

using Clock = std::chrono::steady_clock;
using menu_picture::Layout;
using menu_picture::Pane;
using play::Act;

constexpr const char* kTag = "touch";
constexpr auto kStepMs = std::chrono::milliseconds(190);
constexpr auto kNoCursorMs = std::chrono::milliseconds(600);
constexpr auto kMaxWalkMs = std::chrono::milliseconds(8000);   // a walk that has not ended by then gives up (reads that never settle)
constexpr auto kRedrawMs = std::chrono::milliseconds(60);      // a picture counts as after a step when kept this long after it
constexpr float kNearPx = 60.f, kMarginPx = 40.f;              // highlighted(), rule 2: a cursor beside one entry
constexpr int kMaxSteps = 30, kMaxStuck = 3, kRest = 3, kMaxSelectors = touch_map::Snapshot::kSelectors;
constexpr int kPointerStableReads = 5;                         // a bobbing cursor must settle before a mouse walk moves it

// An entry: its pane, and the layout instance it is drawn in. A part per entry (the DLC items dialog's choice parts) shows another
// pane of its own for each state (its choice or button pane numbered by state: the selected and the other entry swap names
// when the selection moves), so such entries are told by their instance (by_inst), others by their pane.
struct Entry {
    uint64_t ptr = 0, inst = 0;
    float x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    float cx() const { return (x0 + x1) * 0.5f; }
    float cy() const { return (y0 + y1) * 0.5f; }
};

struct State {
    bool on = false;
    bool pointer_source = false;
    Act then = Act::None;
    uint64_t screen = 0;            // the top screen the walk started on
    std::vector<Entry> list;        // reading order
    int target = -1;
    uint64_t sels[kMaxSelectors] = {};   // selector mode: the candidate selectors (n_sels of them), 0 = pointer mode
    int n_sels = 0;
#if NXRT_TESTTOOLS
    bool dry = false;               // set_dry_run
#endif
    bool by_inst = false;           // each entry has a layout instance of its own (see Entry)
    bool probed = false;            // selector mode: the one step away that tells agreeing selectors apart was taken
    Pane ref;                       // the touched pane (its list's name stem)
    int at = -1;                    // the highlighted (pointer mode: selected) entry before the last step
    uint64_t target_pane = 0;
    int observed = -1, stable_reads = 0;
    Act last = Act::None;           // the last step
    int steps = 0, stuck = 0, rest = 0;
    Clock::time_point next{}, seen{};   // no step before next; the selection was last read then
    Clock::time_point started{}, stepped{};
};
State g;

uint64_t inst_of(const Pane& p, const std::vector<Layout>& layouts) {
    return p.lay >= 0 && static_cast<size_t>(p.lay) < layouts.size() ? layouts[static_cast<size_t>(p.lay)].ptr : 0;
}

Entry entry_of(const Pane& p, const std::vector<Layout>& layouts) { return {p.ptr, inst_of(p, layouts), p.x0, p.y0, p.x1, p.y1}; }

// Which list entry pane p of a picture (with its layouts) is, -1 when none.
int entry_index(const Pane& p, const std::vector<Layout>& layouts) {
    if (!p.item) return -1;
    const uint64_t inst = g.by_inst ? inst_of(p, layouts) : 0;
    for (size_t i = 0; i < g.list.size(); ++i)
        if (g.by_inst ? inst == g.list[i].inst && menu_picture::same_list(p, g.ref) : p.ptr == g.list[i].ptr) return static_cast<int>(i);
    return -1;
}

// Rows: entries whose centres lie within half an entry's height of the row's first; rows top to bottom, each left to right.
void reading_order(std::vector<Entry>& v) {
    std::sort(v.begin(), v.end(), [](const Entry& a, const Entry& b) { return a.cy() < b.cy(); });
    std::vector<int> row(v.size(), 0);
    for (size_t i = 1, first = 0; i < v.size(); ++i) {
        if (v[i].cy() - v[first].cy() > (v[first].y1 - v[first].y0) * 0.5f) first = i;
        row[i] = static_cast<int>(first);
    }
    std::vector<std::pair<int, Entry>> keyed;
    for (size_t i = 0; i < v.size(); ++i) keyed.push_back({row[i], v[i]});
    std::stable_sort(keyed.begin(), keyed.end(), [](const auto& a, const auto& b) { return a.first != b.first ? a.first < b.first : a.second.cx() < b.second.cx(); });
    for (size_t i = 0; i < v.size(); ++i) v[i] = keyed[i].second;
}

const Pane* collect_list(uint64_t pane, const std::vector<Pane>& panes, const std::vector<Layout>& layouts) {
    const auto hit = std::find_if(panes.begin(), panes.end(), [pane](const Pane& p) { return p.ptr == pane; });
    if (!pane || hit == panes.end() || !hit->item) return nullptr;
    g.list.clear();
    for (const Pane& p : panes)
        if (p.item && menu_picture::same_list(p, *hit)) g.list.push_back(entry_of(p, layouts));
    reading_order(g.list);
    g.ref = *hit;
    g.target = static_cast<int>(std::find_if(g.list.begin(), g.list.end(), [pane](const Entry& e) { return e.ptr == pane; }) - g.list.begin());
    if (g.target < 0 || static_cast<size_t>(g.target) >= g.list.size()) return nullptr;
    return &*hit;
}

bool entries_by_instance() {
    return std::all_of(g.list.begin(), g.list.end(), [](const Entry& e) {
        return e.inst && std::count_if(g.list.begin(), g.list.end(), [&e](const Entry& o) { return o.inst == e.inst; }) == 1;
    });
}

// The d-pad step from entry f toward entry t; None when they overlap (no direction).
Act toward(const Entry& f, const Entry& t) {
    const float dx = t.cx() - f.cx(), dy = t.cy() - f.cy();
    if (std::fabs(dy) > std::max(f.y1 - f.y0, t.y1 - t.y0) * 0.5f) return dy > 0 ? Act::DpadDown : Act::DpadUp;
    if (std::fabs(dx) > std::max(f.x1 - f.x0, t.x1 - t.x0) * 0.5f) return dx > 0 ? Act::DpadRight : Act::DpadLeft;
    return Act::None;
}

// Entry t lies the way step a goes from entry f (its main axis).
bool lies(Act a, const Entry& f, const Entry& t) {
    switch (a) {
        case Act::DpadDown: return t.cy() > f.cy();
        case Act::DpadUp: return t.cy() < f.cy();
        case Act::DpadRight: return t.cx() > f.cx();
        case Act::DpadLeft: return t.cx() < f.cx();
        default: return false;
    }
}

Act give_up(const char* why) {
    NXLOG_I(kTag, "menu walk: gave up (%s) after %d steps, nothing pressed", why, g.steps);
    g.on = false;
    return Act::None;
}

Act finish() {
#if NXRT_TESTTOOLS
    const bool dry = g.dry;
#else
    constexpr bool dry = false;
#endif
    NXLOG_D(kTag, "menu walk: on entry %d of %zu after %d steps (%s) -> %s%s", g.target, g.list.size(), g.steps,
            g.n_sels ? "selector, 1 candidate" : "pointer", play::act_info(g.then).name, dry ? " (dry run, not pressed)" : "");
    g.on = false;
    return dry ? Act::None : g.then;
}

Act take_step(Act a, Clock::time_point now) {
    ++g.steps;
    g.last = a;
    g.next = now + kStepMs;
    g.stepped = now;
    return a;
}

// The list entry the game highlights now, from the current pane picture (a picture kept after the last step); -1 when it cannot be
// read. Rule 1: a cursor pane drawn in the layout instance of exactly one entry (a choice part carries its own finger cursor: the DLC
// items dialog). Rule 2, else: the cursor panes that lie within kNearPx of one entry and kMarginPx nearer to it than to any other
// entry all mark the same entry (a cursor part of its own beside the entry: the Camera hub's triangle).
int highlighted() {
    const menu_picture::Picture& s = menu_picture::picture();
    const int age = menu_picture::age_ms();
    if (age < 0 || age > touch_map::kPictureMaxMs || s.at < g.stepped + kRedrawMs) return -1;
    std::vector<const Pane*> e(g.list.size(), nullptr);
    for (const Pane& p : s.panes)
        if (const int i = entry_index(p, s.layouts); i >= 0) e[static_cast<size_t>(i)] = &p;
    if (std::find(e.begin(), e.end(), nullptr) != e.end()) return -1;
    int one = -1;
    bool many = false;
    for (const Pane& c : s.panes) {
        if (!c.cursor || c.lay < 0) continue;
        for (size_t i = 0; i < e.size(); ++i) {
            if (e[i]->lay != c.lay) continue;
            if (one >= 0 && one != static_cast<int>(i)) many = true;
            one = static_cast<int>(i);
        }
    }
    if (one >= 0 && !many) return one;
    one = -1;
    for (const Pane& c : s.panes) {
        if (!c.cursor) continue;
        float best = 1e9f, second = 1e9f;
        int at = -1;
        for (size_t i = 0; i < e.size(); ++i) {
            const float d = e[i]->dist(c.cx(), c.cy());
            if (d < best) { second = best; best = d; at = static_cast<int>(i); }
            else if (d < second) second = d;
        }
        if (best > kNearPx || second < best + kMarginPx) continue;
        if (one >= 0 && one != at) return -1;
        one = at;
    }
    return one;
}

// Selector mode: the highlighted entry now, cross-checked with the candidate selectors.
Act step_selector(Clock::time_point now) {
    const int cur = highlighted();
    int idx[kMaxSelectors], kept = 0;   // each selector's index read once: a second read could differ and drop every selector
    const touch_map::Snapshot snap = touch_map::snapshot();
    for (int k = 0; k < g.n_sels; ++k) idx[k] = snap.selected(g.sels[k]);
    for (int k = 0; cur >= 0 && k < g.n_sels; ++k)
        if (idx[k] == cur) ++kept;
    if (cur < 0 || !kept) {   // not readable yet, or the picture and the selectors do not agree yet (a scan lags a tick)
        if (now - g.seen <= kNoCursorMs) return Act::None;
        return give_up(cur < 0 ? "the highlighted entry cannot be read" : "no selector follows the highlighted entry");
    }
    g.seen = now;
    for (int k = 0, n = g.n_sels; k < n; ++k)   // keep the selectors whose index is the highlighted entry's place
        if (idx[k] != cur) { g.sels[k] = 0; }
    g.n_sels = static_cast<int>(std::remove(g.sels, g.sels + g.n_sels, 0ull) - g.sels);
    if (g.steps > 0) {
        if (cur == g.at) {
            if (++g.stuck >= kMaxStuck) return give_up("the selection did not move");
        } else if (!lies(g.last, g.list[static_cast<size_t>(g.at)], g.list[static_cast<size_t>(cur)])) {
            return give_up("the selection moved against the picture");
        } else {
            g.stuck = 0;
        }
    }
    if (g.steps >= kMaxSteps) return give_up("too many steps");
    size_t to = static_cast<size_t>(g.target);
    if (cur == g.target) {
        if (g.n_sels == 1) return finish();
        // two selectors still agree: one step away (toward the nearest other entry) tells them apart, the walk then comes back; once
        // only, a second time on the entry with several left gives up
        if (g.probed) return give_up("the entry is highlighted but the selectors cannot be told apart");
        g.probed = true;
        float best = 1e9f;
        for (size_t i = 0; i < g.list.size(); ++i) {
            const float d = std::hypot(g.list[i].cx() - g.list[to].cx(), g.list[i].cy() - g.list[to].cy());
            if (static_cast<int>(i) != g.target && d < best) { best = d; to = i; }
        }
    }
    const Act a = toward(g.list[static_cast<size_t>(cur)], g.list[to]);
    if (a == Act::None) return give_up("the entry overlaps the selected one");
    g.at = cur;
    return take_step(a, now);
}

// Pointer mode: the menu pointer's selected pane now.
Act step_pointer_selection(Clock::time_point now, bool require_stable) {
    const std::vector<Layout>* layouts = nullptr;
    const Pane* sel = menu_picture::pointer_selected(&layouts);
    if (!sel) {
        g.rest = 0;
        g.observed = -1;
        g.stable_reads = 0;
        return now - g.seen > kNoCursorMs ? give_up("no cursor") : Act::None;
    }
    g.seen = now;
    const int fi = entry_index(*sel, *layouts);
    if (fi < 0) return give_up("the selection is not in the touched list");
    if (require_stable) {
        if (fi == g.observed) {
            ++g.stable_reads;
        } else {
            g.observed = fi;
            g.stable_reads = 1;
        }
        if (now < g.next || g.stable_reads < kPointerStableReads) return Act::None;
    }
    const Entry f = entry_of(*sel, *layouts);
    const Entry& t = g.list[static_cast<size_t>(g.target)];
    if (fi == g.target) return ++g.rest >= kRest ? finish() : Act::None;
    g.rest = 0;
    if (g.steps > 0 && fi == g.at && ++g.stuck >= kMaxStuck) return give_up("the selection did not move");
    if (fi != g.at) g.stuck = 0;
    if (g.steps >= kMaxSteps) return give_up("too many steps");
    const Act a = toward(f, t);
    if (a == Act::None) return give_up("the entry overlaps the selected one");
    if (require_stable)
        NXLOG_I(kTag, "menu walk: mouse step %s from entry %d toward %d of %zu", play::act_info(a).name, fi, g.target, g.list.size());
    g.at = fi;
    return take_step(a, now);
}

}  // namespace

void install() { g = State{}; }

bool start(uint64_t pane, Act then) {
    g.on = false;
    g.pointer_source = false;
    const auto& panes = menu_picture::picture().panes;
    const auto& layouts = menu_picture::picture().layouts;
    const Pane* hit = collect_list(pane, panes, layouts);
    if (!hit) {
        NXLOG_I(kTag, "menu walk: no entry under the finger, nothing pressed");
        return false;
    }
    g.by_inst = entries_by_instance();
    const touch_map::Snapshot snap = touch_map::snapshot();
    g.screen = snap.top.screen;
    g.n_sels = 0;
    const int selectors = snap.n_sels;
    for (int k = 0; k < selectors; ++k)
        if (snap.sels[k].count == static_cast<int>(g.list.size())) g.sels[g.n_sels++] = snap.sels[k].ptr;
    const bool pointer = !g.n_sels;
    if (pointer && (selectors || !menu_picture::pointer_active())) {
        NXLOG_I(kTag, "menu walk: '%s' entry %d of %zu, %s, nothing pressed", hit->name, g.target, g.list.size(),
                selectors ? "no selector of the top screen has that size" : "no selector and no menu pointer");
        return false;
    }
    g.on = true;
    g.target_pane = pane;
    g.then = then;
    g.at = -1;
    g.last = Act::None;
    g.steps = g.stuck = g.rest = 0;
    g.probed = false;
    g.next = g.seen = g.started = Clock::now();
    g.stepped = {};
    NXLOG_D(kTag, "menu walk: to '%s' entry %d of %zu (%s), then %s", hit->name, g.target, g.list.size(), pointer ? "pointer" : "selector",
            play::act_info(then).name);
    return true;
}

bool start_pointer(const std::vector<Pane>& panes, const std::vector<Layout>& layouts, uint64_t pane, Act then) {
    stop();
    g.on = false;
    g.pointer_source = true;
    const Pane* hit = collect_list(pane, panes, layouts);
    if (!hit) {
        NXLOG_I(kTag, "menu walk: mouse has no current entry, nothing pressed");
        return false;
    }
    g.by_inst = entries_by_instance();
    if (!menu_picture::pointer_active()) {
        NXLOG_I(kTag, "menu walk: mouse on '%s' has no active menu selection, nothing pressed", hit->name);
        return false;
    }
    const std::vector<Layout>* selected_layouts = nullptr;
    const Pane* selected = menu_picture::pointer_selected(&selected_layouts);
    if (!selected || entry_index(*selected, *selected_layouts) < 0) {
        NXLOG_I(kTag, "menu walk: mouse on '%s' has no selected entry in its list, nothing pressed", hit->name);
        return false;
    }
    g.target_pane = pane;
    g.n_sels = 0;
    g.on = true;
    g.then = then;
    g.at = -1;
    g.last = Act::None;
    g.steps = g.stuck = g.rest = 0;
    g.observed = -1;
    g.stable_reads = 0;
    g.probed = false;
    g.next = g.seen = g.started = Clock::now();
    g.stepped = {};
    NXLOG_I(kTag, "menu walk: mouse to '%s' entry %d of %zu, then %s", hit->name, g.target, g.list.size(), play::act_info(then).name);
    return true;
}

Act step() {
    if (!g.on || g.pointer_source) return Act::None;
    const Clock::time_point now = Clock::now();
    if (now < g.next) return Act::None;
    if (touch_map::snapshot().top.screen != g.screen) return give_up("the screen changed");
    if (now - g.started > kMaxWalkMs) return give_up("the walk took too long");
    return g.n_sels ? step_selector(now) : step_pointer_selection(now, false);
}

Act step_pointer(const std::vector<Pane>& panes) {
    if (!g.on || !g.pointer_source) return Act::None;
    const Clock::time_point now = Clock::now();
    if (now - g.started > kMaxWalkMs) return give_up("the walk took too long");
    if (std::none_of(panes.begin(), panes.end(), [](const Pane& p) { return p.ptr == g.target_pane; }))
        return give_up("the clicked entry is no longer drawn");
    return step_pointer_selection(now, true);
}

Act pointer_frame(const std::vector<Pane>& panes, const std::vector<Layout>& layouts, uint64_t pane, bool hover, bool click) {
    if (!pane) {
        stop_pointer();
        return Act::None;
    }
    if (click || hover) {
        const bool same_target = g.pointer_source && g.target_pane == pane;
        if (same_target && !g.on) {
            const std::vector<Layout>* selected_layouts = nullptr;
            const Pane* selected = menu_picture::pointer_selected(&selected_layouts);
            if (selected && entry_index(*selected, *selected_layouts) == g.target) {
                if (!click) return Act::None;
                g.then = Act::BtnA;
                return finish();
            }
        }
        if (!same_target || !g.on) {
            if (!start_pointer(panes, layouts, pane, click ? Act::BtnA : Act::None)) return Act::None;
        } else if (click) {
            g.then = Act::BtnA;
        }
    }
    return step_pointer(panes);
}

#if NXRT_TESTTOOLS
void set_dry_run(bool on) { g.dry = on; }
#endif

void stop() {
    if (g.on) NXLOG_D(kTag, "menu walk: stopped after %d steps, nothing pressed", g.steps);
    g.on = false;
}

void stop_pointer() {
    if (g.pointer_source) {
        if (g.on) NXLOG_D(kTag, "menu walk: mouse walk stopped after %d steps, nothing pressed", g.steps);
        g.on = false;
        g.pointer_source = false;
        g.target_pane = 0;
    }
}

}  // namespace nxrt::games::pkp::menu_walk
