// SPDX-License-Identifier: GPL-3.0-or-later
// Game layer, the menu module's kept pane picture (pkp_menu_scan.cpp): what another module may read of the pane scanner. With keep on,
// the scanner makes scans of its own every 40 ms and keeps the last complete one: the game draws its UI every other frame at 60 fps,
// so a scan between two draws lacks panes; a scan is complete when its pane count is at least 80 % of the largest of the scans in the
// last 150 ms (time, not frames: the scan rate follows the frame rate). The history restarts at screen_changed, so the first scan
// after a change is kept even when it is much smaller (the bag closing: about 120 panes -> 84).
#pragma once
#include "core/pkp_layout.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <vector>

namespace nxrt::games::pkp::menu_picture {

// The UI plane's canvas: 1920 x 1080, 16:9, y down.
constexpr float kCanvasW = 1920.f, kCanvasH = 1080.f;

struct Pane {
    uint64_t ptr = 0;
    uint32_t lay_id = 0, lay_sub = 0;
    int lay = -1;                      // index into the picture's layouts
    float x0 = 0, y0 = 0, x1 = 0, y1 = 0;   // canvas pixels, y down
    float z = 0;
    uint8_t alpha = 0;
    uint32_t flags = 0;
    bool item = false, cursor = false, slider = false;
    char name[48] = {};
    float cx() const { return (x0 + x1) * 0.5f; }
    float cy() const { return (y0 + y1) * 0.5f; }
    float area() const { return (x1 - x0) * (y1 - y0); }
    bool contains(float x, float y) const { return x >= x0 && x <= x1 && y >= y0 && y <= y1; }
    float dist(float x, float y) const {
        const float dx = std::max({x0 - x, 0.f, x - x1}), dy = std::max({y0 - y, 0.f, y - y1});
        return std::sqrt(dx * dx + dy * dy);
    }
};

// A pane name's length without its trailing number (the parts of one list differ only in that number).
inline size_t stem_len(const char* n) {
    size_t k = std::strlen(n);
    while (k && n[k - 1] >= '0' && n[k - 1] <= '9') --k;
    return k;
}

// Panes are matched by FNV-1a 32 hashes of their names (the layout::kName* / kStem* / kHead* constants), never by name strings:
// name_hash the whole name, stem_hash the name without its trailing number, head_is its first bytes.
inline uint32_t fnv1a(const char* s, size_t n) {
    uint32_t h = 0x811c9dc5u;
    for (size_t i = 0; i < n; ++i) h = (h ^ static_cast<uint8_t>(s[i])) * 0x01000193u;
    return h;
}
inline uint32_t name_hash(const char* n) { return fnv1a(n, std::strlen(n)); }
inline uint32_t stem_hash(const char* n) { return fnv1a(n, stem_len(n)); }
inline bool head_is(const char* n, layout::NameHead h) { return strnlen(n, h.len) == h.len && fnv1a(n, h.len) == h.hash; }

// The number a pane's name ends in (one to four digits: its part number), -1 when it ends in none.
inline int trailing_number(const char* n) {
    const size_t end = std::strlen(n), k = stem_len(n);
    return k == end || end - k > 4 ? -1 : std::atoi(n + k);
}
// The part number of a pane whose name is that stem and a number, else -1.
inline int part_number(const char* n, uint32_t stem) { return stem_hash(n) == stem ? trailing_number(n) : -1; }

// Two entry panes of one list: the same layout id and the same name once its trailing number is cut off (the numbered parts of one
// list; the button instances of one part layout).
inline bool same_list(const Pane& a, const Pane& b) {
    const size_t n = stem_len(a.name);
    return a.lay_id == b.lay_id && n == stem_len(b.name) && std::strncmp(a.name, b.name, n) == 0;
}

struct Layout {
    uint64_t ptr = 0;
    uint32_t id = 0, sub = 0;
    int panes = 0, visible = 0;
};

// Picture point (u, v in 0..1 of the picture, v down; aspect = its width / height) <-> canvas pixels. The game keeps its UI plane 16:9:
// centred at full height in a wider picture; at full width in a narrower one, centred over the taller scene (the menu pointer's rule,
// play/menu_mouse_math.cpp window_to_ui, the same 0.02 tolerance).
inline bool narrow(float aspect) { return aspect < kCanvasW / kCanvasH - 0.02f; }
inline void to_canvas(float u, float v, float aspect, float* x, float* y) {
    const float k = kCanvasW / kCanvasH / aspect;
    *x = (narrow(aspect) ? u : (u - 0.5f) / k + 0.5f) * kCanvasW;
    *y = (narrow(aspect) ? (v - 0.5f) * k + 0.5f : v) * kCanvasH;
}
inline void from_canvas(float x, float y, float aspect, float* u, float* v) {
    const float k = kCanvasW / kCanvasH / aspect, cu = x / kCanvasW, cv = y / kCanvasH;
    *u = narrow(aspect) ? cu : (cu - 0.5f) * k + 0.5f;
    *v = narrow(aspect) ? (cv - 0.5f) / k + 0.5f : cv;
}

struct Picture {
    std::vector<Pane> panes;
    std::vector<Layout> layouts;
    std::chrono::steady_clock::time_point at{};   // when it was kept, {} before the first
};

// Main thread (a feature's frame or remove; the touch feature sets it every frame, on unless its mode is Off): keep on makes the scanner
// keep the picture.
void keep(bool on);
// Any thread (the menu feature's game frame, on player 1's top screen): the top screen changed; a picture kept before this is stale
// (age_ms -1), the completeness history restarts and draws from before it no longer count as drawn lately for any scan.
void screen_changed();
// Main thread: the kept picture, and its age in ms (-1 when there is none since the last screen_changed).
const Picture& picture();
int age_ms();
// Any thread: the layouts with a pane in the kept picture (sorted; replaced, never changed, when a new picture is kept).
std::shared_ptr<const std::vector<uint64_t>> drawn_layouts();
// Main thread: the menu pointer's scan (pkp_menu_pick.cpp, its own scans while it is active): whether it is active, and its selected
// pane (null while inactive or on a grouping pane, layout::kHeadGroup) with that scan's layouts.
bool pointer_active();
const Pane* pointer_selected(const std::vector<Layout>** layouts);
// The drawing thread (pane draw hooks, on the pane they are given): a pane's canvas rectangle from a world matrix m (16 floats; the
// pane's own or a copy), with the pane's size and anchor, as the draw builds its corners; and the draw's visibility rule for the pane
// (forced, or flag 0x100 with alpha and no hidden ancestor).
bool rect_of(uint64_t pane, const float* m, Pane* out);
bool pane_drawn_shown(uint64_t pane);
#if NXRT_TESTTOOLS
void set_test_paused(bool paused);   // the touch probe: no new picture is kept, so the kept one ages past current
#endif

}  // namespace nxrt::games::pkp::menu_picture
