// SPDX-License-Identifier: GPL-3.0-or-later
// Game layer, the mouse in the game's menus (pkp_menu.cpp and the files it is split into): the scan's state, the game's layout and pane
// offsets, and the functions one of those files calls in another. Internal to those files.
#pragma once
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <deque>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "core/pkp_guest.h"
#include "core/pkp_layout.h"
#include "play_game.h"
#include "ui/pkp_menu_picture.h"
#include "ui/pkp_select.h"

namespace nxrt::games::pkp::menu_detail {

constexpr const char* kTag = "pkp";

using guest::rd;

// ---- offsets ----
using layout::kUiMgr;                           // [ptr] the UI manager
// The UI manager (ctor 0x710087bd60) holds two placeable pools of one type (ctor 0x71009fee60), at +0x84808 (A) and +0x8c858 (B). Pool:
// +0x8 free-slot ring, +0x1030 {entry** data, u64 count} of the entries in use (cap 512), +0x8048 mutex*, slots of 48 bytes at +0x2048.
//   pool A entry (looked up by (id, sub) in 0x710087da00 / 0x7100911bc0): +8 u32 id, +12 u32 sub, +32 -> {placeable** data, u64 count} =
//     every instance of that layout, +40 -> ring {placeable** data, u64 size, u64 cap, u64 head, u64 count} = the instances not in use
//     (0x710087da00 pops one when a screen opens).
//   pool B entry (0x7100912aa0, 0x71009125e0): +0 placeable*, +8 u32 id, +12 u32 sub. Seen empty at run time (p5c: 0 layouts).
constexpr uint64_t kPoolA = 0x84e08, kPoolB = 0x8ce58;
constexpr uint64_t kPoolEntries = 0x1030;         // {entry** data, u64 count}
constexpr size_t kEntInstances = 32, kEntFree = 40;
constexpr uint64_t kMaxPoolEntries = 512, kMaxInstances = 64;
constexpr size_t kPlaceableObj = 40, kObjLayout = 16;     // placeable +40 -> object, +16 -> the layout (DoPaneHitTest 0x2611d00)
// layout
using layout::kLayFirstNode;
using layout::kLayPaneCount;
using layout::kLaySentinel;
// pane
using layout::kPaneName;
using layout::kPaneNameLen;
using layout::kPaneParent;
using layout::kPaneWorld;
using layout::kPaneAnchor;
using layout::kPaneSize;
constexpr size_t kPaneTag = 184, kPaneFlags = 260, kPaneIndex = 270, kPaneAlpha = 275;
using menu_picture::kCanvasH;
using menu_picture::kCanvasW;
constexpr size_t kMaxLayouts = 256, kMaxPanes = 4096;

using menu_picture::Layout;

// Which guest pages a scan found readable (ok()), one mem::is_mapped per page and scan. A flat table that a scan clears by bumping its
// generation: the node-based map it replaces freed every node before each scan (two scans a frame in play), and its probes and inserts
// were most of a scan's cost on a phone. A full table starts over (only a cache: a page is then queried again).
class PageCache {
public:
    // The page's cached readability: 1 readable, 0 not, -1 not cached.
    int find(uint64_t page) const {
        if (page == last_page_) return last_mapped_;
        for (size_t i = slot(page);; i = (i + 1) & (kSlots - 1)) {
            if (gen_[i] != gen_now_) return -1;
            if (key_[i] == page) {
                last_page_ = page;
                last_mapped_ = mapped_[i];
                return mapped_[i];
            }
        }
    }
    void add(uint64_t page, bool mapped) {
        if (used_ >= kMaxUsed) clear();
        size_t i = slot(page);
        while (gen_[i] == gen_now_) i = (i + 1) & (kSlots - 1);
        gen_[i] = gen_now_;
        key_[i] = page;
        mapped_[i] = mapped ? 1 : 0;
        ++used_;
        last_page_ = page;
        last_mapped_ = mapped_[i];
    }
    void clear() {
        if (++gen_now_ == 0) {   // the generation wrapped: every slot's stamp could look current again
            std::memset(gen_, 0, sizeof gen_);
            gen_now_ = 1;
        }
        used_ = 0;
        last_page_ = ~0ull;
    }

private:
    static constexpr size_t kSlots = 8192;                  // a power of two
    static constexpr size_t kMaxUsed = kSlots * 3 / 4;     // 24 MiB of distinct guest pages in one scan
    static size_t slot(uint64_t page) { return static_cast<size_t>(((page >> 12) * 0x9E3779B97F4A7C15ull) >> 51); }   // 13 bits
    uint32_t gen_[kSlots] = {};
    uint64_t key_[kSlots] = {};
    uint8_t mapped_[kSlots] = {};
    uint32_t gen_now_ = 1;
    size_t used_ = 0;
    mutable uint64_t last_page_ = ~0ull;
    mutable int last_mapped_ = 0;
};
using menu_picture::Pane;
using menu_picture::same_list;

struct State {
    uint64_t base = mem::kMainBase;
    bool installed = false;
    bool enabled = true;
    int log_level = 1;
    // the frame's scan
    std::vector<Layout> layouts;
    std::vector<Pane> panes;
    int hovered = -1, focused = -1, cursor = -1, slider = -1;
    bool pointer_select_active = false;
    play::Act pointer_activate = play::Act::None;
    select::Target pointer_select_target{};
    uint32_t pointer_select_ticket = 0;
    bool pointer_tab_active = false;
    int pointer_tab_target = -1, pointer_tab_index = -1;
    std::chrono::steady_clock::time_point pointer_tab_started{}, pointer_tab_last{}, pointer_tab_progress{};
    // how pick() found the selection (menus outside play, see pick_extend): 0 the cursor's rule, 1 promoted to the list entry that holds
    // the cursor's part, 2 sibling instances of one button layout (group = their entry panes)
    int mode = 0;
    std::vector<int> group;
    uint64_t mode_sig = 0;
    std::unordered_map<uint32_t, play::Act> key_guides;   // [pkp] menu_key_guides: a key guide layout id -> the button its click sends
    bool active = false;
    uint64_t last_focus = 0, last_hover = 0;   // for the log
    // in-game menus (menu_in_game): a layout with the game's cursor on an entry while the game is in play
    bool ig_enabled = false;
    bool ig_up = false;                // the in-game menu is up (debounced)
    bool ig_left = false;              // play was left (in_game false): the next poll waits ig_hold_until first
    uint32_t ig_hold_until = 0;        // g_frame before which a closed in-game menu is not polled (one "lately" window after play returns)
    int ig_tick = 0, ig_hits = 0, ig_miss = 0;
    bool frame_scanned = false;        // menu_frame scanned this frame (the next poll reuses its result)
    bool frame_present = false;
    uint32_t ig_lay_id = 0, ig_lay_sub = 0;
    char ig_cursor[48] = {};
    std::unordered_set<uint64_t> ig_ignore;   // [pkp] menu_in_game_ignore: layouts (id << 32 | sub) whose cursor never counts (a HUD with a cursor)
    std::atomic<uint32_t> n_ig_opens{0};
    int n_not_drawn = 0;               // this scan: pooled layouts skipped as not drawn
    int rec_panes = 0, rec_with = 0, rec_fallback_layouts = 0;      // this scan: shown panes of drawn layouts, those with a draw record,
    std::vector<uint32_t> rec_ages;                                 // layouts with no fresh record (fallback), the stale records' ages
    // diagnostics
    bool was_up = false;
    uint64_t layout_sig = 0;
    std::unordered_set<uint64_t> dumped;    // layout (id, sub) whose panes were listed
    std::chrono::steady_clock::time_point last_log{};
    uint32_t log_lines = 0;
    std::atomic<uint32_t> n_layouts{0}, n_panes{0}, n_items{0}, n_clicks{0};
    char hover_name[48] = {}, focus_name[48] = {};
    // page readability cache (one VirtualQuery per page and scan)
    PageCache pages;
    // The kept picture (pkp_menu_picture.h; keep_picture, after each touch_scan). screen_epoch counts screen_changed calls (any
    // thread); kept_epoch is the epoch the kept picture was taken in.
    bool keep = false;
    menu_picture::Picture kept;
    std::deque<std::pair<std::chrono::steady_clock::time_point, size_t>> scan_counts;   // the last 150 ms of scans
    std::atomic<uint32_t> screen_epoch{0};
    // g_frame when the top screen last changed (screen_changed, the game thread): a layout or pane last drawn before it is not drawn
    // lately, so a scan's 100 ms never reaches back over a screen change (a tap just after the bag closed hit the dead bag's entries)
    std::atomic<uint32_t> screen_frame{0};
    uint64_t top_screen = 0;           // game_frame (the game thread): player 1's top screen, for the change test
    int top_kind = -1;
    std::chrono::steady_clock::time_point rate_at{};   // frame_tick: the loop rate's window (start, g_frame then)
    uint32_t rate_frame = 0;
    uint32_t kept_epoch = 0;
    std::chrono::steady_clock::time_point scanned_at{};
#if NXRT_TESTTOOLS
    bool scan_paused = false;     // menu_picture::set_test_paused: touch_scan keeps no new picture
#endif
    // drawn_layouts(), written with the kept picture under kept_lays_m
    std::mutex kept_lays_m;
    std::shared_ptr<const std::vector<uint64_t>> kept_lays = std::make_shared<const std::vector<uint64_t>>();
};

State& st();

// ---- reading the game's panes (pkp_menu_scan.cpp) ----
bool ok(uint64_t a, uint64_t n);
bool has(const std::string& s, const char* k);
bool rect_from(const float* m, float m14, uint32_t size, uint8_t anchor, Pane* out);
bool log_ok(bool force = false);
extern bool g_trace_pick;
void scan();
bool touch_scan();   // main thread, once per play-mode frame (menu_frame), with keep on: a scan every 40 ms, then keep_picture; true when it scanned
void log_layouts();

// ---- the layouts the game draws (pkp_menu_draw.cpp) ----
using layout::DrawSite;
using layout::kDrawSites;
extern std::atomic<uint32_t> g_frame;
extern std::atomic<uint64_t> g_draw_calls;
extern std::atomic<uint64_t> g_pane_table_full;
constexpr uint32_t kDrawnFrames = 3;   // the floor of g_drawn_frames
extern uint32_t g_drawn_frames;   // drawn_recent / pane_record: drawn within this many play-mode frames (the last 100 ms, frame_tick)
void frame_tick();                // once per play-mode frame (menu_in_game): g_frame + 1, g_drawn_frames from the measured loop rate
bool drawn_recent(uint64_t lay);
bool draw_hooks_live();
enum { kNoRecord = 0, kStale = 1, kFresh = 2 };
int pane_record(uint64_t pane, Pane* out, uint32_t* age);
int hook_pane_draw(::Ctx* c, uint64_t, void* user);
bool pane_shown(uint64_t pane, uint32_t flags);

// ---- the selection (pkp_menu_pick.cpp) ----
void pick(float px, float py, bool inside);

}  // namespace nxrt::games::pkp::menu_detail

namespace nxrt::games::pkp {

bool key_guide_drawn(const menu_detail::State& s);   // pkp_menu_in_game.cpp

}  // namespace nxrt::games::pkp
