// SPDX-License-Identifier: GPL-3.0-or-later
// In-game Options: the PC settings of the F1 page, as tabs and rows of the game's own Settings screen. [pkp] options_menu, on by default.
// Nothing reaches the save file: the rows read and write the Settings behind controls.ini, the same store as the F1 page, or a [pkp] key
// of the game ini (Row::key, settings::set_*).
//
// How the game's Options screen works (main 2.0.1a, static reading):
//  * Rows come from a data table of records of 24 bytes, by id. A record names its tab, type, value count and text. Our slots' ids and
//    records differ by build (pkp_options_ids.cpp).
//  * The screen's value vector (ptr +0xa8, count +0xb0, 12-byte {id, cur, saved}) has one element per id and is filled when the screen opens.
//  * 0x7100e81b3c (player, id, mode, item) reads (mode 1) or applies (2, 3) the value at item + 0x358; unknown ids do nothing.
//  * 0x710100fce0 (widget, value count - 1, id) names the values from a table that ends at id 0x24: a new choice row crashes without a hook.
//  * Text ids above 800 are skipped by the game's guards; text 0xa8 is a bare "show this string" entry in every language.
//
// 14 ids for about 60 rows, so the ids are slots: only one tab shows at a time, and a tab change rewrites the slot records and swaps
// the slot values in the vector. Each tab is a model (pkp_options_model.h) that holds its values (cur / orig) and its rows; changes reach
// Settings and the game ini only when the screen commits (0x10092a0), and a discard drops them.
// Long lists and decimals are sliders whose numeric text is replaced by the row's own (hook after 0x710100f0a0's text call).
// Hooks are the sites listed in recomp/games/pkp/main.sites.
// The files it is split into: pkp_options_internal.h.
#include "ui/pkp_options.h"
#include "ui/pkp_options_model.h"
#include "ui/pkp_select.h"
#include "core/pkp_guest.h"
#include "core/pkp_layout.h"
#include "core/pkp_settings.h"
#include "core/pkp_text.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <string>
#include <vector>

#include "nxrt/hooks.h"
#include "nxrt/log.h"
#include "nxrt/memory.h"
#include "play_game.h"
#include "play_types.h"

namespace nxrt::games::pkp {
namespace options_detail {

namespace {

constexpr uint64_t kOpen = M(0x111fae8);         // Options screen, open (vtable +0x38)
constexpr uint64_t kOption = M(0xf7713c);        // option get/set
constexpr uint64_t kValueNames = M(0x1129780);   // choice widget: value names
constexpr uint64_t kRowDrawn = M(0x1124a74);     // inline, after the row's draw called its value widget (x19 = the row)
constexpr uint64_t kSliderText = M(0x1128c54);   // inline, in the slider's update after its number was drawn (x19 = the row, w20 = the value)
constexpr uint64_t kTextById = M(0xfb5100);      // (widget, slot, text id): sets the description
constexpr uint64_t kStore = M(0x1125100);        // (screen, id, value, flag): a row's value changed
constexpr uint64_t kCommit = M(0x11227e0);       // (screen, commit): commit or revert the value vector
constexpr uint64_t kTabPrev = M(0x112773c), kTabNext = M(0x1127924);   // the screen's tab change
constexpr uint64_t kRebuildList = M(0x11205a0);  // (screen) row list for the current tab
constexpr uint64_t kRedraw = M(0x11208c0);       // (screen, 1, 1, 0) as the game's tab change calls it
constexpr uint64_t kCursor = M(0x1121c68);       // (screen, 1) as the game's tab change calls it
constexpr uint64_t kListCap = M(0x112c500);      // inline at the bl that sizes the tab list (w1 = capacity)
constexpr uint64_t kBarList = M(0x112ce14);      // inline in the tab bar build: the game's tabs are in the list (x0/x22 = list, x19 = screen)
constexpr uint64_t kBarState = M(0x112ce3c);     // inline at the bl that picks the bar's layout for its tab count (x21 = bar, x9 = the table, w1 = the entry)
constexpr uint64_t kBarIcons = M(0x112cebc);     // inline before the bar's icons are set, once per build (x21 = bar)
constexpr uint64_t kClockText = M(0xfa44f8);     // (hour, minute, out): the time of day as text, in the layout of the game language (out holds 0x1000 bytes)
constexpr uint64_t kBarTitle = M(0xfa9780);      // (bar, title byte): the title under the bar
constexpr uint64_t kBarTitleBuild = M(0x112cfc8), kBarTitleChange = M(0x112da34), kBarTitleChangeAlt = M(0x112dae4);   // its return addresses in the Options bar (x19 = the bar's holder)
using layout::kChildOf;
constexpr uint64_t kRowId = 0x420, kItemValue = 0x358;
constexpr uint64_t kScreenState = 0x90, kScreenMode = 0xa4;   // u32 the screen's mode: 9 builds the two-tab bar
constexpr uint64_t kVecPtr = 0xa8, kVecCount = 0xb0, kMode = 0x358, kCategory = 0x360, kGroup = 0x361, kTabIndex = 0x364, kDirty = 0x385;
constexpr uint32_t kCustomText = 801;         // past the game's guards (1..800): text id 801 + slot is that slot's description
constexpr uint32_t kFirstValueSlot = 7;       // text slots of the value names
constexpr uint32_t kSliderSlot = 0x14, kLabelSlot = 4, kTitleSlot = 0x19;
using layout::kLayoutOf;
using layout::kPaneKind;
using layout::kTextPane;
constexpr uint64_t kPaneIndex = M(0xb54c84);     // the slot to pane lookup (with layout::kLayoutOf)
constexpr uint32_t kPaneWidth = 0xf0;         // int16, text pane
constexpr int16_t kSliderTextWidth = 420;     // room for the longest value name above the slider
constexpr uint8_t kFirstId = ids::kFirst;
constexpr uint8_t kNoGroup = 0xee;            // a slot not used by the current tab
constexpr uint8_t kFirstOrder = 40;           // after the game's own rows of the tab
constexpr uint8_t kCellClass = 0x49;
constexpr uint32_t kFirstCell = 0x62b;        // the bar's cell widgets, 16 of them

// ---- tabs ------------------------------------------------------------------------------------------------------------------------

struct Tab {
    const char* title;      // nullptr: the game's own title
    uint8_t group;          // record +0x12
    TabModel* model;        // nullptr: none of our rows
    bool mods = false;      // the mods' rows only: not there in Vanilla Mode
    int8_t icon = -1;       // ours: the icon tools/settings_tab_icons.py baked for it (its place in kOurTabs)
};

StaticTab g_sound{kSoundRows, &refresh_audio_devices}, g_display{kDisplayRows, &keep_open_resolution}, g_performance{kPerformanceRows}, g_graphics{kGraphicsRows},
    g_picture{kPictureRows}, g_mouse{kMouseRows}, g_controller{kControllerRows};
JoinedTab g_time_events{time_tab(), events_tab()};

// The bar has 16 cells (kFirstCell) and its layout table (hook_bar_state) has 16 entries, all used. So Time and Events are one tab (owner's
// call, 2026-12-21), and the mods' tabs have pages (pkp_options_mods.cpp).

// The game's own tabs in its bar order: a game tab's index is the game's, its group the one the game's tab change writes
// (main+0x298701c: 1, 2, 4, 3).
const Tab kGameOwnTabs[] = {
    {nullptr, 1, nullptr},   // Game
    {nullptr, 2, nullptr},   // Camera
    {nullptr, 4, nullptr},   // added in 3.0.0 (title byte 0x4d, icons 0x1d3 / 0x1d2)
    {nullptr, 3, &g_sound},  // Sound, which carries our sound rows
};
constexpr int kGameTabs = static_cast<int>(std::size(kGameOwnTabs));

// Ours, after the game's, in this order. Groups 1..4 and 13 (Notes) are the game's.
const Tab kOurTabs[] = {
    {"Display", 18, &g_display},
    {"Performance", 5, &g_performance},
    {"Graphics", 6, &g_graphics},
    {"Picture", 7, &g_picture},
    {"Keyboard & Mouse", 8, &g_mouse},
    {"Controller", 9, &g_controller},
    {"Gameplay", 10, &gameplay_tab(), true},
    {"Inventory", 17, &inventory_tab(), true},
    {"Time & Events", 11, &g_time_events},
    {"Players & Online", 16, &players_tab()},   // player requests and online events
    {"Cheats", 12, &all_cheats_tab(), true},
    {"Achievements", 14, &progress_tab(), true},
};
static_assert(std::size(kOurTabs) == icons::kTabs, "one baked icon per tab of ours");
static_assert(kGameTabs + std::size(kOurTabs) <= 16, "the tab bar has 16 cells");

// The tabs of the bar: the game's, then ours with their icons. Made once, when the settings are known.
const std::vector<Tab>& tabs() {
    static const std::vector<Tab> all = [] {
        const bool vanilla = settings::get_bool(settings::Key::Vanilla);
        std::vector<Tab> out(std::begin(kGameOwnTabs), std::end(kGameOwnTabs));
        for (size_t i = 0; i < std::size(kOurTabs); ++i) {
            if (vanilla && kOurTabs[i].mods) continue;
            out.push_back(kOurTabs[i]);
            out.back().icon = static_cast<int8_t>(i);
        }
        return out;
    }();
    return all;
}
int tab_count() { return static_cast<int>(tabs().size()); }

// ---- state -------------------------------------------------------------------------------------------------------------------------

struct State {
    uint64_t base = 0;
    uint64_t child = 0;
    bool active = false, bar_extended = false;
    bool bar_logged = false;   // the tab bar's build was logged for this open
    int tab = 0;
    uint8_t* rec[kSlots] = {};
    std::array<uint64_t, kDirtySlot> capture_widgets{};
    int rows = 0;              // the shown tab's rows when its list was built: a switch brings or takes rows later
    int rebuild = 0;           // the shown tab changed: game frames until its list is built again (rebuild_here); 0 none
} g;

using guest::rd;
using guest::wr;
using guest::call;

// The string is copied below the guest stack pointer: the game reads it as guest memory.
void set_text(::Ctx* c, uint64_t widget, uint32_t slot, const char* s) { text::set_string(c, g.base, widget, slot, s); }

int row_slot(uint32_t id) { return id >= kFirstId && id < kFirstId + kDirtySlot ? static_cast<int>(id - kFirstId) : -1; }
int row_count(int tab) { return tabs()[tab].model ? tabs()[tab].model->count() : 0; }
// The shown tab's model when the id is one of its rows, else nullptr; *row is the row.
TabModel* shown(uint32_t id, int* row) {
    *row = row_slot(id);
    return g.active && *row >= 0 && *row < row_count(g.tab) ? tabs()[g.tab].model : nullptr;
}

constexpr int kNoValues[kSlots] = {};
const int* cur_of(int tab) { return tabs()[tab].model ? tabs()[tab].model->cur : kNoValues; }
const int* orig_of(int tab) { return tabs()[tab].model ? tabs()[tab].model->orig : kNoValues; }

// Changes the vector does not hold: every other tab's, and the shown tab's rows that are not on screen.
bool has_changes(int shown_tab) {
    for (int t = 0; t < tab_count(); ++t)
        if (const TabModel* m = tabs()[t].model)
            if (t == shown_tab ? m->hidden_changes() : m->changed()) return true;
    return false;
}

void write_records(int tab) {
    const TabModel* m = tabs()[tab].model;
    g.rows = row_count(tab);
    for (int slot = 0; slot < kSlots; ++slot) {
        uint8_t* r = g.rec[slot];
        if (!r) continue;
        const bool row = slot != kDirtySlot && slot < g.rows;
        const Shape sh = row ? m->shape(slot) : Shape{};
        const uint16_t text = static_cast<uint16_t>(kCustomText + slot);
        std::memcpy(r, &text, 2);
        std::memcpy(r + 2, &text, 2);
        std::memset(r + 8, 1, 10);                   // shown in every screen mode
        r[0x13] = 2;                                 // general options: a slot stays in the value vector whatever the tab
        r[0x16] = 3;                                 // as every other row
        r[0x15] = static_cast<uint8_t>(kFirstOrder + slot);   // a nonzero order is what makes the row exist
        r[0x12] = row ? tabs()[tab].group : kNoGroup;
        r[4] = row && !sh.choices ? 2 : 1;
        r[6] = 1;                                    // the dirty scan skips rows with 0 here
        r[5] = r[7] = 0;
        if (!row) continue;
        r[5] = static_cast<uint8_t>(std::clamp(m->def(slot), sh.lo, sh.hi));
        r[6] = static_cast<uint8_t>(sh.hi);          // a choice: its value count - 1
        r[7] = static_cast<uint8_t>(sh.lo);
    }
}

template <class F> void each_slot_element(F&& f) {
    const uint64_t ptr = rd<uint64_t>(g.child + kVecPtr), n = rd<uint64_t>(g.child + kVecCount);
    for (uint64_t i = 0; i < n; ++i) {
        const uint64_t e = ptr + i * 12;
        const uint8_t id = rd<uint8_t>(e);
        if (id >= kFirstId && id < kFirstId + kSlots) f(id - kFirstId, e);
    }
}

void vector_to_store() {
    TabModel* m = tabs()[g.tab].model;
    if (!m) return;
    each_slot_element([m](int slot, uint64_t e) { if (slot != kDirtySlot) m->cur[slot] = rd<int>(e + 4); });
}

void store_to_vector() {
    const bool other_tabs = has_changes(g.tab);
    const int *cur = cur_of(g.tab), *orig = orig_of(g.tab);
    each_slot_element([other_tabs, cur, orig](int slot, uint64_t e) {
        wr<int>(e + 4, slot == kDirtySlot ? 0 : cur[slot]);
        wr<int>(e + 8, slot == kDirtySlot ? (other_tabs ? 1 : 0) : orig[slot]);
    });
    if (other_tabs) wr<uint8_t>(g.child + kDirty, 1);
}

// ---- hooks -------------------------------------------------------------------------------------------------------------------------

// What each tab of this build is, once per open: a run's log shows the game's own tabs and groups (6.8).
void log_tabs() {
    for (int t = 0; t < tab_count(); ++t) {
        const Tab& tab = tabs()[t];
        NXLOG_I(kTag, "options: tab %d: group %u, %s, %d rows of the game's, %d rows of ours, icon %d", t, static_cast<unsigned>(tab.group),
                tab.title ? tab.title : "the game's", ids::game_rows(tab.group),
                tab.model ? tab.model->count() : 0, static_cast<int>(tab.icon));
    }
}

int hook_open(::Ctx* c, uint64_t, void*) {
    const uint64_t child = c->x[0];
    g.bar_logged = false;
    g.capture_widgets.fill(0);
    uint8_t** rec = ids::records(c, g.base);
    if (rec) std::copy(rec, rec + kSlots, g.rec);
    if (!rec || !g.rec[0]) {
        static bool logged = false;
        if (!logged) NXLOG_W(kTag, "options: the option records were not found, the PC rows stay hidden");
        logged = true;
        return 0;
    }
    g.active = rd<uint8_t>(child + kCategory) == 2 && rd<int>(child + kMode) != 9;
    if (!g.active) {                                 // the second player's screen and the online screens keep the game's rows only
        for (uint8_t* r : g.rec) r[0x12] = kNoGroup;
        return 0;
    }
    const bool returning = rd<uint8_t>(child + 0x388ull) != 0;   // back from Button Assignments: the changes so far stay
    g.child = child;
    g.tab = std::clamp(rd<int>(child + kTabIndex), 0, tab_count() - 1);
    if (g.tab >= kGameTabs) wr<uint8_t>(child + kGroup, tabs()[g.tab].group);   // the game's table only knows its own tabs
    if (!returning)
        for (const Tab& t : tabs())
            if (t.model) t.model->open();
    write_records(g.tab);
    log_tabs();
    return 0;
}

int hook_option(::Ctx* c, uint64_t, void*) {
    const uint32_t id = c->x[1] & 0xff;
    if (!g.active || id < kFirstId || id >= kFirstId + kSlots) return 0;
    if (static_cast<uint32_t>(c->x[2]) == 1) wr<int>(c->x[3] + kItemValue, id == kFirstId + kDirtySlot ? 0 : cur_of(g.tab)[id - kFirstId]);
    return 1;                                        // mode 2 and 3: hook_commit applies every tab at once
}

constexpr int kRebuildFrames = 20;   // see rebuild_here

int hook_commit(::Ctx* c, uint64_t, void*) {
    if (!g.active || c->x[0] != g.child) return 0;
    vector_to_store();
    if (c->x[1] & 1) {
        Apply a{play::current_settings()};
        for (const Tab& t : tabs())
            if (t.model) t.model->commit(a);
        if (a.changed) play::apply_settings(a.s);   // main thread, next frame; also writes controls.ini
        for (const Tab& t : tabs())
            if (t.model) t.model->accept();
        if (row_count(g.tab) != g.rows) {            // a switch of the page brought or took rows; the game still draws the old list now
            tabs()[g.tab].model->enter();
            g.rebuild = kRebuildFrames;
        }
    } else if (rd<uint8_t>(g.child + 0x37a) != 0 || rd<int>(g.child + 0x354) != 0) {   // "No": the game puts its own rows back too; with both 0 it only redraws
        for (const Tab& t : tabs())
            if (t.model) t.model->revert();
    }
    store_to_vector();
    return 0;                                        // the game commits its own rows
}

// Rewrites the slot records for the shown tab's rows and swaps its values into the vector; the game's row list is then built again.
void show_tab(::Ctx* c) {
    g.rebuild = 0;
    g.capture_widgets.fill(0);
    write_records(g.tab);
    store_to_vector();
    call(c, g.base + kRebuildList, g.child);
    call(c, g.base + kRedraw, g.child, 1, 1, 0);
}

// show_tab after a press: the row stays under the cursor and in its place on the screen (a second tap there must meet the same row).
// Not from hook_store: after the store the pressed widget's highlight slides to the pressed value (0x1125cf8 / 0x1125e64 start it), and a
// list built during the slide keeps that place, not the row's own value. kRebuildFrames is the slide's length with room.
void rebuild_here(::Ctx* c) {
    const uint64_t sel = screens::selector(g.child, 0);
    const int at = sel ? screens::selected(sel) : -1;
    const int first = sel && guest::ok(sel, layout::kSelFirstRow + 4) ? rd<int32_t>(sel + layout::kSelFirstRow) : -1;
    vector_to_store();   // a plain row moved since the press is only in the vector
    show_tab(c);
    if (at > 0) select::request({select::Family::Selector, screens::Kind::Settings, 0, at, first});
}

// TabModel::tap_presses of the row under the cursor (press_row_selected): its list entry is {u32 kind 0x27, u8 option id}.
bool press_row_now() {
    const uint64_t sel = screens::selector(g.child, 0);
    const int at = sel ? screens::selected(sel) : -1;
    const uint64_t model = at >= 0 && at < screens::count(sel) ? guest::deref(sel + layout::kSelModel) : 0;
    const uint64_t entry = model ? guest::deref(model) + static_cast<uint64_t>(at) * 12 : 0;
    int row = -1;
    if (!guest::ok(entry, 12) || rd<uint32_t>(entry) != 0x27) return false;
    const TabModel* m = shown(rd<uint8_t>(entry + 4), &row);
    return m && m->tap_presses(row);
}
std::atomic<bool> g_press_row{false};   // press_row_now of the last game frame, for the main thread

// The screen takes input: shown, no question ("save your changes?") and no page of its own over it.
bool takes_input(uint64_t child) {
    return guest::ok(child + kScreenState, 4) && rd<uint32_t>(child + kScreenState) - 1u <= 1 && rd<int>(child + 0x350) == 0 &&
           rd<uint8_t>(child + 0x387ull) == 0;
}

int hook_store(::Ctx* c, uint64_t, void*) {
    int row = -1;
    TabModel* m = c->x[0] == g.child ? shown(c->x[1] & 0xff, &row) : nullptr;
    if (!m) return 0;
    const int pos = static_cast<int>(c->x[2]);
    switch (m->shape(row).use) {
        case Use::Value: return 0;
        case Use::Live:
            m->cur[row] = pos;
            m->preview(row, pos);
            return 0;
        case Use::Capture:                           // wait for the new key (pkp_options_capture.h)
            capture::begin(*m->capture(row));
            return 0;
        case Use::Press:                             // the model acts and sets its values; the list is built again, since a widget
            vector_to_store();                       // that moved shows its new position, not the vector's, until then
            m->press(row, pos);
            store_to_vector();
            g.rebuild = kRebuildFrames;
            return 1;
        case Use::ReadOnly: return 1;
        case Use::Rows:
            vector_to_store();
            m->pick(row, pos);
            store_to_vector();
            g.rebuild = kRebuildFrames;
            return 1;
    }
    return 0;
}

int change_tab(::Ctx* c, int dir) {
    const uint64_t child = c->x[0];
    if (!g.active || child != g.child) return 0;
    if (!takes_input(child)) {
        c->x[0] = 0;
        return 1;
    }
    vector_to_store();
    g.tab = (g.tab + dir + tab_count()) % tab_count();
    wr<int>(child + kTabIndex, g.tab);
    wr<uint8_t>(child + kGroup, tabs()[g.tab].group);
    show_tab(c);
    call(c, g.base + kCursor, child, 1);
    c->x[0] = 1;
    return 1;
}
int hook_tab_prev(::Ctx* c, uint64_t, void*) { return change_tab(c, -1); }
int hook_tab_next(::Ctx* c, uint64_t, void*) { return change_tab(c, 1); }

void hook_list_cap(::Ctx* c, uint64_t, void*) { c->x[1] = static_cast<uint64_t>(tab_count()); }

// The kind the game gives each entry of the bar's list, in its low word (`mov w10, #0x34`).
constexpr uint64_t kBarEntryKind = 0x34;

void hook_bar_list(::Ctx* c, uint64_t, void*) {
    const uint32_t mode = rd<uint32_t>(c->x[19] + kScreenMode);
    g.bar_extended = mode != 9;
    wr<int>(c->x[0] + 0x78, g.bar_extended ? tab_count() : kGameTabs);   // the list's columns: L and R only move within a row of the grid
    const uint64_t list = rd<uint64_t>(c->x[0] + 8);
    const uint64_t game_entries = list ? rd<uint64_t>(list + 8) : 0;
    if (!g.bar_logged) {   // the game's own entry count is what tells its tab count (4; 2 in mode 9)
        g.bar_logged = true;
        NXLOG_I(kTag, "options: tab bar build: mode %u, %s, %llu entries of the game's, %d tabs of this build (%d the game's)", mode,
                g.bar_extended ? "ours added" : "the game's only", static_cast<unsigned long long>(game_entries), tab_count(), kGameTabs);
    }
    if (!g.bar_extended || !list) return;
    for (uint64_t i = kGameTabs; i < static_cast<uint64_t>(tab_count()); ++i) {   // the list's {ptr, size, capacity} of {u64 (index << 32 | kind), u32 0}
        const uint64_t size = rd<uint64_t>(list + 8);
        if (size == rd<uint64_t>(list + 0x10)) break;
        const uint64_t e = rd<uint64_t>(list) + size * 12;
        wr<uint64_t>(e, i << 32 | kBarEntryKind);
        wr<uint32_t>(e + 8, 0);
        wr<uint64_t>(list + 8, size + 1);
    }
}

void hook_bar_state(::Ctx* c, uint64_t, void*) {
    if (!g.bar_extended) return;
    wr<uint8_t>(c->x[21] + 0xa4, static_cast<uint8_t>(tab_count()));
    c->x[1] = rd<uint32_t>(c->x[9] + (tab_count() - 1) * 4);   // the 16 entries are 17 - the tab count
}

// The game sets the icons of its own three cells after this; ours get theirs here (pkp_options_icons.cpp).
void hook_bar_icons(::Ctx* c, uint64_t, void*) {
    if (!g.bar_extended) return;
    const uint64_t bar = c->x[21];
    const uint64_t cls = (c->x[31] - 0x20) & ~uint64_t{0xf};
    const bool painted = icons::prepare(c, g.base, cls, cls - 0x10);
    for (uint32_t i = kGameTabs; i < static_cast<uint32_t>(tab_count()); ++i) {
        wr<uint16_t>(cls, 0);
        const uint64_t cell = call(c, g.base + kChildOf, bar + 0x48, kFirstCell + i, cls, 0, 0, cls - 0x10);
        if (!cell || rd<uint16_t>(cls) != kCellClass) continue;
        icons::set_cell(c, g.base, cell + 0x30, tabs()[i].icon, painted, cls - 0x10);
    }
}

// The title function is shared by every screen with a tab bar, and the creature list reuses the bar's address after Options closed (#494):
// only the Options bar's own calls are ours. Each of them has just stored the tab at x19 + 0xac.
int hook_bar_title(::Ctx* c, uint64_t, void*) {
    const uint64_t ret = c->x[30] - g.base;
    if (!g.bar_extended || (ret != kBarTitleBuild && ret != kBarTitleChange && ret != kBarTitleChangeAlt)) return 0;
    const int tab = rd<int>(c->x[19] + 0xac);
    if (tab < kGameTabs || tab >= tab_count()) return 0;
    set_text(c, c->x[0], kTitleSlot, tabs()[tab].title);
    return 1;
}

int hook_value_names(::Ctx* c, uint64_t, void*) {
    int row = -1;
    const TabModel* m = shown(c->x[2] & 0xff, &row);
    if (!m) return row >= 0;   // a row a switch took, drawn once more from the old list: the game has no names for any id of ours
    char buf[128];
    for (int i = 0; i < m->shape(row).choices; ++i) set_text(c, c->x[0], kFirstValueSlot + i, m->value_text(row, i, buf, sizeof buf));
    return 1;
}

uint64_t text_pane(::Ctx* c, uint64_t widget, uint32_t slot);

void set_slider_text(::Ctx* c, uint64_t widget, const TabModel& model, int row, int pos) {
    // The number pane is too narrow for the longer captions used by the PC sliders.
    if (const uint64_t pane = text_pane(c, widget, kSliderSlot)) {
        if (rd<int16_t>(pane + kPaneWidth) < kSliderTextWidth) wr<int16_t>(pane + kPaneWidth, kSliderTextWidth);
    }
    char buf[128];
    set_text(c, widget, kSliderSlot, model.value_text(row, pos, buf, sizeof buf));
}

void hook_row_drawn(::Ctx* c, uint64_t, void*) {
    int row = -1;
    const TabModel* m = shown(rd<uint8_t>(c->x[19] + kRowId), &row);
    if (!m) return;
    set_text(c, c->x[19], kLabelSlot, m->label(row));
    if (m->shape(row).use == Use::Capture) {
        g.capture_widgets[row] = c->x[19];
        set_slider_text(c, c->x[19], *m, row, capture::kMid);
    }
}

// The widget's text pane for a slot, 0 if there is none.
uint64_t text_pane(::Ctx* c, uint64_t widget, uint32_t slot) {
    const uint64_t pane = slot_pane(c, rd<uint64_t>(widget + 0x68), slot);
    return pane && rd<uint8_t>(pane + kPaneKind) == kTextPane ? pane : 0;
}

void hook_slider_text(::Ctx* c, uint64_t, void*) {
    int row = -1;
    const TabModel* m = shown(rd<uint8_t>(c->x[19] + kRowId), &row);
    if (!m || m->shape(row).choices) return;
    set_slider_text(c, c->x[19], *m, row, static_cast<int>(c->x[20]));
}

int hook_text_by_id(::Ctx* c, uint64_t, void*) {
    const uint32_t id = c->x[2] & 0xffff;
    if (id < kCustomText || id >= kCustomText + kDirtySlot) return 0;
    const int row = static_cast<int>(id - kCustomText);
    const TabModel* m = g.active && row < row_count(g.tab) ? tabs()[g.tab].model : nullptr;
    if (!m) return 1;
    char buf[512];
    std::snprintf(buf, sizeof buf, "%s%s", m->desc(row), m->restart(row) ? " Applies after a restart." : "");
    set_text(c, c->x[0], static_cast<uint32_t>(c->x[1]), buf);
    return 1;
}

// frame boundary, main thread: the key capture of capture rows
void frame(bool, double, play::GameFrame*) { capture::frame(g.active); }

void game_frame(::Ctx* c) {
    const CaptureClient* client = capture::take_redraw();
    if (!g.active || !guest::ok(g.child + kScreenState, 4) || rd<uint32_t>(g.child + kScreenState) - 1u > 1) {
        g.rebuild = 0;
        g_press_row.store(false, std::memory_order_relaxed);
        return;
    }
    g_press_row.store(press_row_now(), std::memory_order_relaxed);
    if (g.rebuild && takes_input(g.child) && --g.rebuild == 0) rebuild_here(c);   // not under a question
    if (!client) return;
    const TabModel* model = tabs()[g.tab].model;
    if (!model) return;
    for (int row = 0; row < model->count(); ++row) {
        if (model->capture(row) != client) continue;
        const uint64_t widget = g.capture_widgets[row];
        // Scrolling can recycle the widget between the press and the capture result.
        if (guest::ok(widget + kRowId, 1) && rd<uint8_t>(widget + kRowId) == kFirstId + row)
            set_slider_text(c, widget, *model, row, capture::kMid);
        return;
    }
}

void install(const FeatureInstall& in) {
    in.hooks.add_entry(in.base + kClockText, &hook_clock_text);   // clock_format works without the Settings tabs too
    if (!settings::get_bool(settings::Key::OptionsMenu)) return;
    const uint64_t base = in.base;
    g.base = base;
    capture::set_host(in.host);
    in.hooks.add_entry(base + kOpen, &hook_open);
    in.hooks.add_entry(base + kOption, &hook_option);
    in.hooks.add_entry(base + kValueNames, &hook_value_names);
    in.hooks.add_inline(base + kRowDrawn, &hook_row_drawn);
    in.hooks.add_inline(base + kSliderText, &hook_slider_text);
    in.hooks.add_entry(base + kTextById, &hook_text_by_id);
    in.hooks.add_entry(base + kCommit, &hook_commit);
    in.hooks.add_entry(base + kStore, &hook_store);
    in.hooks.add_entry(base + kTabPrev, &hook_tab_prev);
    in.hooks.add_entry(base + kTabNext, &hook_tab_next);
    in.hooks.add_inline(base + kListCap, &hook_list_cap);
    in.hooks.add_inline(base + kBarList, &hook_bar_list);
    in.hooks.add_inline(base + kBarState, &hook_bar_state);
    in.hooks.add_inline(base + kBarIcons, &hook_bar_icons);
    in.hooks.add_entry(base + kBarTitle, &hook_bar_title);
    ids::install(in.hooks, base);
    NXLOG_I(kTag, "options: PC settings in the game's menu are on (%d tabs)", tab_count());
}

}  // namespace

uint64_t slot_pane(::Ctx* c, uint64_t handler, uint32_t slot) {
    const uint64_t source = handler ? rd<uint64_t>(handler + 8) : 0;
    const uint64_t layout = source ? call(c, g.base + kLayoutOf, source) : 0;
    if (!layout || rd<uint16_t>(layout + 0x92) <= slot) return 0;
    const uint32_t index = static_cast<uint32_t>(call(c, g.base + kPaneIndex, handler, slot));
    const uint32_t count = static_cast<uint32_t>(call(c, rd<uint64_t>(rd<uint64_t>(layout + 0x10) + 0x20), layout + 0x10));
    uint64_t node = index < count ? rd<uint64_t>(layout + 0x20) : 0;
    for (uint32_t i = 0; node && i < index; ++i) node = rd<uint64_t>(node + 8);
    return rd<uint64_t>(node ? node + 0x10 : layout + 0x28);
}

void remove() {
    icons::restore();
    ids::restore();
    std::fill(std::begin(g.rec), std::end(g.rec), nullptr);
}

}  // namespace options_detail

bool press_row_selected() { return options_detail::g_press_row.load(std::memory_order_relaxed); }

const Feature kOptionsFeature = {.name = "options", .install = &options_detail::install, .remove = &options_detail::remove,
                                 .frame = &options_detail::frame, .game_frame = &options_detail::game_frame};

}  // namespace nxrt::games::pkp
