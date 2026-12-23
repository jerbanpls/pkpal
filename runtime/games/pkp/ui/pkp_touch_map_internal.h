// SPDX-License-Identifier: GPL-3.0-or-later
// Game layer, native touch: what the touch map's files share (pkp_touch_map.cpp: the state, the tick and `at`;
// pkp_touch_map_entries.cpp: the entry rules; pkp_touch_map_prompts.cpp: the key guide records, prompts and own buttons).
#pragma once
#include "ui/pkp_touch_map.h"
#include "core/pkp_layout.h"
#include "ui/pkp_menu_picture.h"
#include "ui/pkp_screens.h"
#include "ui/pkp_key_guide.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <mutex>
#include <vector>

namespace nxrt::games::pkp::touch_map::detail {

inline constexpr const char* kTag = "touch";

using menu_picture::Layout;
using menu_picture::Pane;
using menu_picture::head_is;
using menu_picture::name_hash;
using menu_picture::part_number;
using menu_picture::stem_hash;
using menu_picture::trailing_number;
using play::Act;
using screens::Kind;

// What the tick read about the top screen (-1: not read / not this kind).
struct Screen {
    Kind kind = Kind::None;
    uint32_t cls = 0;                                   // its UI class (screens::Top::cls)
    uint64_t screen = 0;
    int grid_first = -1, grid_last = -1, handy_first = -1, handy_last = -1, page = -1;   // the bag (-1: a range it does not have)
    int bag_state = -1;                                 // the bag's state (layout::kBagState)
    int choices = -1;                                   // the talk window: its choice count, 0 with no choice box shown
    uint64_t list = 0;                                  // the shown child list (select::shown_list), 0 when none
    select::List list_kind = select::List::None;
    int list_first = -1, list_count = -1;               // the list's entry in cell 0 (-1 while it takes no input), its count
    int list_cols = 1, list_rows = 0;                   // its columns and visible rows
    int list_top = -1;                                  // the first row in view (the selector's own first row; cell 0 is shift rows above)
    int tabs = -1;                                      // the Pokedex's category tabs (its selector 0's count)
    bool lower_header = false;                          // the screen under the top one can draw the L / R header too
    int pc_cols[2] = {-1, -1};                     // the PC: its rows' column counts (selectors 1 and 2)
    std::chrono::steady_clock::time_point since{};      // when this screen (pointer and class) came on top
};

// The key guide parts the game filled, by part layout: the action and its button (the input manager's action table), the widget that
// filled it and in which of its passes. The widget fills its parts together (one pass, within kPassNs); a part it did not fill in its
// latest pass has been given another prompt by a path that is not hooked (the world's handy bag row sets its item prompt, the take-out
// prompt (ZL) and the use prompt (A), by itself; after a take-out only the in-hand prompt is refilled and the old take-out part shows the use prompt): its button is not known. The world's two widgets (the prompt list, the handy bag row) refill their parts in every frame, about 0.1 ms per pass.
// Eviction (both tables) never takes a record or a widget whose part layout is in the kept picture (menu_picture::drawn_layouts):
// the oldest one not drawn goes; so a drawn part always has its record and its widget, and the A guard reads drawn parts only.
// seq: the fill order of a record (the oldest one is evicted first). prev: the widget's pass before its latest one (a reader
// between two parts of one pass would see the parts not filled yet as stale: the Bag prompt would read act None about once a second).
// at: when the part was last filled (the unmapped outside rule: a prompt row widget shared by a screen and the one it opens over is
// refilled when the new screen's prompts show).
struct Guide {
    uint64_t layout = 0, widget = 0, seq = 0;
    uint32_t pass = 0;
    uint16_t action = 0;
    int button = -1;
    bool hold = false;
    uint16_t label = 0;   // the row's label (key_guide::Record)
    std::chrono::steady_clock::time_point at{};
    // when its current run of fills began, and the touch map tick of its last fill: a fill more than kRunTicks ticks after the last
    // starts a new run. The world's prompt widgets (the handy row, the prompt list) refill every frame while shown, so their run began
    // before any screen opened over them; ticks, not time, so a stall (a screen's first open hitches the game thread) breaks no run
    std::chrono::steady_clock::time_point run{};
    uint32_t tick = 0;
};
constexpr uint32_t kRunTicks = 2;
struct WidgetPass { uint64_t widget = 0; uint32_t pass = 0, prev = 0; std::chrono::steady_clock::time_point at{}; };
constexpr auto kPassNs = std::chrono::milliseconds(5);
constexpr size_t kGuides = 64;   // ten screens' worth of prompt parts (six per set)
constexpr size_t kWidgets = 8;   // widgets whose latest pass is tracked

struct State {
    uint64_t base = 0;
    std::mutex m;   // screen, snap and guides
    Screen screen;
    Snapshot snap;
    Guide guides[kGuides];
    WidgetPass passes[kWidgets];   // the world shows two at once (the prompt list, the handy bag row); each screen opened adds its own
    uint32_t pass = 0;
    uint64_t seq = 0;
    std::atomic<uint32_t> ticks{0};   // touch map ticks (game frames of a touch mode): the prompt records' run gap
    // A fill was dropped (every slot of a table held a drawn part): the A guard blocks until that part is recorded or no longer drawn.
    bool full = false;
    uint64_t full_layout = 0;      // the dropped part's layout
    int page_logged = -1;          // main thread (at): the page selector last logged as disagreeing with a bag slot at rest
    uint64_t top_screen = 0;       // tick: the top screen and class last seen, and since when (Screen::since)
    uint32_t top_cls = 0;
    std::chrono::steady_clock::time_point top_since{};
#if NXRT_TESTTOOLS
    size_t guides_cap = kGuides, widgets_cap = kWidgets;   // set_test_tables: the table sizes in use
    std::atomic<bool> test_no_handy{false};                 // set_test_no_handy
#endif
};
extern State g;

// What a prompt part (its kNameFrame frame) stands for, from the key guide parts recorded by part_filled: not a recorded part, a part
// whose button is known (filled in its widget's latest pass), or one given another prompt since (stale: its button is not known).
struct Guides {
    Guide list[kGuides];
    WidgetPass passes[kWidgets];
    bool full = false;
    std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now();
    Guides() {
        std::lock_guard<std::mutex> lock(g.m);
        std::memcpy(list, g.guides, sizeof list);
        std::copy(std::begin(g.passes), std::end(g.passes), std::begin(passes));
        full = g.full;
    }
    const Guide* of(const Pane& frame, const std::vector<Layout>& layouts) const {
        const uint64_t lay = frame.lay >= 0 && static_cast<size_t>(frame.lay) < layouts.size() ? layouts[static_cast<size_t>(frame.lay)].ptr : 0;
        for (const Guide& gd : list)
            if (lay && gd.layout == lay) return &gd;
        return nullptr;
    }
    // Fresh: filled in its widget's latest pass, or in the one before while the latest is still being filled (within kPassNs). A
    // widget no longer tracked (evicted by a newer one) is not known to have refilled the part: stale too, never fresh.
    bool stale(const Guide& gd) const {
        return std::none_of(std::begin(passes), std::end(passes), [&](const WidgetPass& w) {
            return w.widget == gd.widget && (w.pass == gd.pass || (w.prev == gd.pass && now - w.at <= kPassNs));
        });
    }
    // Its widget was evicted: whether the part still shows what was recorded is not known either way.
    bool untracked(const Guide& gd) const {
        return std::none_of(std::begin(passes), std::end(passes), [&gd](const WidgetPass& w) { return w.widget == gd.widget; });
    }
    // A fresh in-hand prompt (an item in hand) drawn in the picture: its widget, 0 when none.
    uint64_t in_hand(const std::vector<Pane>& panes, const std::vector<Layout>& layouts) const {
        for (const Pane& p : panes) {
            const Guide* gd = name_hash(p.name) == layout::kNameFrame ? of(p, layouts) : nullptr;
            if (gd && !stale(*gd) && gd->action == layout::kActionPutAway) return gd->widget;
        }
        return 0;
    }
    Act act(const Guide& gd) const { return stale(gd) ? Act::None : act_of_button(gd.button); }
};

// pkp_touch_map_prompts.cpp
void part_filled(::Ctx* c, const key_guide::Part& p);
bool header_kind(Kind kind);
Act page_button(const Pane& p, const Screen& sc);
void set_pane(Where* w, const Pane& p);
bool set_shape(Where* w, const Pane& part, const std::vector<Pane>& panes);
bool paged_box(const std::vector<Pane>& panes, uint64_t screen);
bool page_button_at(const std::vector<Pane>& panes, const Screen& sc, float px, float py, Where* w);
bool prompt_at(const std::vector<Pane>& panes, const std::vector<Layout>& layouts, float px, float py, Where* w);
bool thumb_at(const std::vector<Pane>& panes, const std::vector<Layout>& layouts, const Guides& guides, const Screen& sc,
              float px, float py, Where* w, bool pages_only = false);
bool move_wheel_at(const std::vector<Pane>& panes, float px, float py, Where* w);
bool cross_at(const std::vector<Pane>& panes, float px, float py, Where* w);
bool photo_button_at(const std::vector<Pane>& panes, float px, float py, Where* w);
bool input_button_at(const std::vector<Pane>& panes, const Screen& sc, float px, float py, Where* w);
bool handy_toggle_at(const std::vector<Pane>& panes, const Screen& sc, float px, float py, Where* w);

// pkp_touch_map_entries.cpp
int choice_part(const Pane& p);
int choice_index(int part, int count);
bool entry_of(const Pane& p, const std::vector<Pane>& panes, const Screen& sc, select::Target* t);
const Pane* list_entry_at(const std::vector<Pane>& panes, float px, float py);
const Pane* choice_window(const std::vector<Pane>& panes);
Pane hit_rect(const Pane& p, const Pane* window);
void set_entry_shape(Where* w, const Pane& p);
int settings_steps(const std::vector<Pane>& panes, const Pane& row, float px, bool* on_values);
struct Bar { float x0 = 0, x1 = 0, knob = -1.f; };
Bar bar_of(const std::vector<Pane>& panes, int lay);
bool pc_panel(const std::vector<Pane>& panes);

}  // namespace nxrt::games::pkp::touch_map::detail
