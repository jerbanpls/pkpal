// SPDX-License-Identifier: GPL-3.0-or-later
// Game layer, touch mode 2: the game's own key guide prompts drawn larger (pkp_prompt_scale.h).
//
// Which panes: the key guide widget places one instance of its part layout per entry (ui/pkp_key_guide.h); every pane of such an
// instance has that instance as its layout (pane + layout::kPaneLayout). The key guide client below records each filled part's layout
// with its widget, so a pane draw of a recorded layout is a prompt pane, and the parts of one widget are one row.
// How: at each pane draw (the pane draw sites, before the draw reads the world matrix), the pane's world matrix and those of its
// ancestors in the part are scaled by k about the row's anchor: its axes times k, its position moved k times as far from the anchor.
// The anchor is the row's outer edge (the union of the row's drawn pills and glyphs, not frames or texts: a frame is as wide as the
// longest text the part may hold): right or left when the row sits right or left of the centre, its centre when the row is centred;
// bottom or top by the same rule. The union is the one of the row's last drawn frame (the row is known only once its parts drew), from
// the matrices as the game built them. k is clamped so the row stays inside the visible canvas.
// The game builds the world matrices in its update, only for panes whose animation or ancestors changed (ui/pkp_touch_drag.cpp's note);
// a child is built from its parent's world matrix. So the game's own matrices are put back at each game frame (layout::kFrameStep,
// before the update): no child is ever built from a scaled parent, and a matrix still equal to the one written is the game's base.
// A window pane (the pill, a nine-slice) builds its nine quads from the matrix of the update, not the draw's (ui/pkp_cross_guide.cpp
// #683): its quads are scaled at the quad builder instead, in its own units, by the same anchor and k.
// The menu's draw records copy the matrices after this hook (pkp_game.cpp order), so the touch map's prompt rectangles, thumb margins
// and press highlights are the scaled ones with no change there.
#include "ui/pkp_prompt_scale.h"
#include "core/pkp_guest.h"
#include "core/pkp_layout.h"
#include "core/pkp_settings.h"
#include "input/pkp_play.h"
#include "input/pkp_touch_controls.h"
#include "input/pkp_touch_mode.h"
#include "ui/pkp_key_guide.h"
#include "ui/pkp_menu_picture.h"
#include "ui/pkp_screens.h"
#include "ui/pkp_touch_map.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>

#include "nxrt/log.h"

namespace nxrt::games::pkp::prompt_scale {
namespace {

using guest::ok;
using guest::rd;
using menu_picture::kCanvasH;
using menu_picture::kCanvasW;
using menu_picture::name_hash;
using menu_picture::Pane;

constexpr const char* kTag = "touch";
constexpr int kParts = 64;                 // part layouts remembered (six parts per widget, a few widgets)
constexpr int kRows = 8;                   // widgets drawn at once
constexpr int kMats = 256;                 // panes scaled per frame
constexpr uint32_t kRowFresh = 30;         // game frames a row's last union stays usable (the UI draws every other frame at 60 fps)
constexpr float kCentred = 240.f;          // canvas px: a row whose centre is this near the canvas centre is scaled about its centre
constexpr int kObstacles = 128;            // rectangles a row must not grow over
constexpr float kPanelArea = kCanvasW * kCanvasH / 6.f;   // a pane this large is a panel or a backdrop, not something a row covers
constexpr float kShrinkStep = 0.05f;
constexpr float kSlotInset = 20.f;         // canvas px: a pouch slot part is 128 px, its drawn disc about 88

struct Box {
    float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f;
    bool valid() const { return x1 > x0 && y1 > y0; }
    void add(const Box& b) { x0 = std::min(x0, b.x0), y0 = std::min(y0, b.y0), x1 = std::max(x1, b.x1), y1 = std::max(y1, b.y1); }
    void add(const Pane& p) { add(Box{p.x0, p.y0, p.x1, p.y1}); }
    bool overlaps(const Box& o) const { return x0 < o.x1 && o.x0 < x1 && y0 < o.y1 && o.y0 < y1; }
    // o's centre is inside, or more than half of o is: what "covers" means for a screen's pane (a row may lap a bar's or a strip's edge)
    bool covers(const Box& o) const {
        const float cx = (o.x0 + o.x1) * 0.5f, cy = (o.y0 + o.y1) * 0.5f;
        const float w = std::min(x1, o.x1) - std::max(x0, o.x0), h = std::min(y1, o.y1) - std::max(y0, o.y0);
        return (cx > x0 && cx < x1 && cy > y0 && cy < y1) || (w > 0.f && h > 0.f && w * h * 2.f > (o.x1 - o.x0) * (o.y1 - o.y0));
    }
    Box scaled(float ax, float ay, float k) const { return {ax + k * (x0 - ax), ay + k * (y0 - ay), ax + k * (x1 - ax), ay + k * (y1 - ay)}; }
};

// What a row must not grow over (main thread, from the kept picture and the own controls): the move HUD, the pouch, the own
// controls, and the screen's drawn panes outside the key guide parts that are not grouping panes (layout::kHeadGroupAny) or panels (kPanelArea): its
// entries, texts, counters and bars (a list beside its row, the sort and filter bars above it, a grid). The HUD, the pouch, the own controls and other rows count at any overlap (strict);
// a screen's pane only once the row covers it (Box::covers): a row may lap a help strip's lower edge at 150 %. A screen pane the row is
// already over at its own size is ignored; a strict obstacle the row already touches at its own size keeps it at 100 %.
struct Obstacle {
    Box b;
    char what[48] = {};
    bool strict = true;
};

struct Part { std::atomic<uint64_t> layout{0}, widget{0}; };

// One widget's row (draw thread).
struct Row {
    uint64_t widget = 0;
    uint32_t frame = 0, last_frame = 0;   // the frame acc is for; the frame last was drawn in
    Box acc, last;                        // the row's drawn pills and glyphs this frame, and in its last two drawn frames (canvas px)
    Box prev;                             // the last drawn frame's alone
    float ax = 0, ay = 0, k = 1.f;        // the anchor (canvas px) and scale for this frame
    char why[48] = {};                    // what bounded k below the asked scale
    uint32_t acc_screen = 0, last_screen = 0;   // the screen acc / last were drawn on
    uint32_t logged_screen = 0;           // the screen and scale last logged (once per screen and change, from a union of that screen)
    float logged_k = 0;
};

// One pane's matrix (draw thread; the game frame puts the game's back).
struct Mat {
    uint64_t pane = 0, mp = 0;
    uint32_t frame = 0;
    float base[16], wrote[16];
    float wx = 0, wy = 0, k = 1.f;        // the anchor in layout units, the scale written
    bool window = false, text = false;
    float fbase[3], fwrote[3];            // a text pane: its font size x, y and character spacing (layout::kTextFont*)
};
constexpr size_t kTextFields[3] = {layout::kTextFontW, layout::kTextFontH, layout::kTextSpacingField};

// Threads: the pane draws run on several guest threads at once, the game frame on the game thread, the window quads on the main thread;
// rows and matrices are under m (taken only for prompt panes, after the cheap tests).
constexpr uint32_t kTailFrames = 4;

struct State {
    uint64_t base = 0;
    std::mutex m;
    Part parts[kParts];
    std::atomic<uint32_t> next_part{0};
    Row rows[kRows];
    Mat mats[kMats];
    std::atomic<uint32_t> frame{1};       // game frames (the game frame's tick)
    std::atomic<bool> windows{false};     // a window pane is scaled this frame (the quad hook's early out)
    std::atomic<bool> photo{false};       // photo mode: left out
    std::atomic<float> want{1.5f};        // [pkp] touch_prompt_size / 100 (main thread, live)
    uint32_t gen = ~0u;
    Obstacle obstacles[kObstacles];       // under m
    int n_obstacles = 0;
    std::atomic<uint32_t> screen{1};      // player 1's top screen, a new number at each change (game thread)
    uint64_t top_screen = 0;
    int top_kind = -1;
    uint32_t obstacles_logged = 0;        // main thread: the screen whose obstacles were logged
    bool photo_logged = false;            // game thread
    uint32_t tail = 0;                    // game thread: game frames still restored after mode 2 ended (a draw in flight at its end)
    std::atomic<uint64_t> n_panes{0}, n_quads{0}, n_texts{0};   // panes scaled (text panes among them), window quads scaled
};
State g;

// The part's layout belongs to the widget's row (any thread).
void record(uint64_t lay, uint64_t widget) {
    for (Part& r : g.parts)
        if (r.layout.load(std::memory_order_relaxed) == lay) {
            r.widget.store(widget, std::memory_order_relaxed);
            return;
        }
    Part& r = g.parts[g.next_part.fetch_add(1, std::memory_order_relaxed) % kParts];
    r.layout.store(0, std::memory_order_relaxed);
    r.widget.store(widget, std::memory_order_relaxed);
    r.layout.store(lay, std::memory_order_release);
}

// Key guide client (guest thread): a filled part.
void part_filled(::Ctx* c, const key_guide::Part& p) {
    if (!touch_mode::visuals()) return;
    const uint64_t lay = key_guide::layout_of(c, p);
    if (lay && p.widget) record(lay, p.widget);
}

uint64_t widget_of(uint64_t lay) {
    for (const Part& r : g.parts)
        if (r.layout.load(std::memory_order_acquire) == lay) return r.widget.load(std::memory_order_relaxed);
    return 0;
}

Row& row_of(uint64_t widget) {
    Row* old = &g.rows[0];
    for (Row& r : g.rows) {
        if (r.widget == widget) return r;
        if (r.frame < old->frame) old = &r;
    }
    *old = Row{};
    old->widget = widget;
    return *old;
}

Mat* mat_of(uint64_t pane, uint32_t f) {
    Mat* free = nullptr;
    for (Mat& m : g.mats) {
        if (m.pane == pane) return &m;
        if (!free && (m.pane == 0 || f - m.frame > kRowFresh)) free = &m;
    }
    if (free) *free = Mat{};
    return free;
}

// The visible canvas (authored px): the layout camera's size over the layout scale, centred on the canvas.
void visible(float* x0, float* y0, float* x1, float* y1) {
    const float s = play_ui_layout_scale();
    const float hw = s > 0.f ? play_ui_canvas_width() * 0.5f / s : kCanvasW * 0.5f, hh = s > 0.f ? play_ui_canvas_height() * 0.5f / s : kCanvasH * 0.5f;
    *x0 = kCanvasW * 0.5f - hw, *x1 = kCanvasW * 0.5f + hw, *y0 = kCanvasH * 0.5f - hh, *y1 = kCanvasH * 0.5f + hh;
}

// A new frame for the row: the union just finished becomes the last one, and this frame's anchor and k come from it.
void roll(Row& r, uint32_t f) {
    // The union of the last two drawn frames: the parts of one row may draw on alternate frames (phone run: the handy row read
    // 934..1200 on one frame and 828..936 on the next), and an anchor from one frame alone would jump.
    if (r.acc.valid()) {
        const bool join = r.prev.valid() && r.acc_screen == r.last_screen && r.frame - r.last_frame <= 2;
        r.last = r.acc;
        if (join) r.last.add(r.prev);
        r.prev = r.acc;
        r.last_frame = r.frame;
        r.last_screen = r.acc_screen;
    }
    r.acc = Box{};
    r.frame = f;
    r.k = 1.f;
    const Box& b = r.last;
    if (!b.valid() || f - r.last_frame > kRowFresh) return;
    const float cx = (b.x0 + b.x1) * 0.5f, cy = (b.y0 + b.y1) * 0.5f;
    r.ax = std::fabs(cx - kCanvasW * 0.5f) < kCentred ? cx : cx > kCanvasW * 0.5f ? b.x1 : b.x0;
    r.ay = cy > kCanvasH * 0.5f ? b.y1 : b.y0;
    float vx0, vy0, vx1, vy1;
    visible(&vx0, &vy0, &vx1, &vy1);
    const float want = g.want.load(std::memory_order_relaxed);
    float k = want;
    if (b.x0 < r.ax) k = std::min(k, (r.ax - vx0) / (r.ax - b.x0));
    if (b.x1 > r.ax) k = std::min(k, (vx1 - r.ax) / (b.x1 - r.ax));
    if (b.y0 < r.ay) k = std::min(k, (r.ay - vy0) / (r.ay - b.y0));
    if (b.y1 > r.ay) k = std::min(k, (vy1 - r.ay) / (b.y1 - r.ay));
    std::snprintf(r.why, sizeof r.why, "%s", k < want ? "the picture's edge" : "");
    // the largest k (in kShrinkStep steps) at which the row covers nothing it did not cover at its own size: the obstacles, and the
    // other rows as they are drawn
    const auto shrink = [&](const Box& o, const char* what, bool strict) {
        const auto hits = [&](const Box& row) { return strict ? row.overlaps(o) : row.covers(o); };
        if (!o.valid()) return;
        if (hits(b)) {   // over it at its own size: a screen pane is ignored, a strict obstacle keeps the row at 1
            if (strict && k > 1.f) k = 1.f, std::snprintf(r.why, sizeof r.why, "%s (touched at 100 %%)", what);
            return;
        }
        bool cut = false;
        while (k > 1.f && hits(b.scaled(r.ax, r.ay, k))) k = std::max(1.f, k - kShrinkStep), cut = true;
        if (cut) std::snprintf(r.why, sizeof r.why, "%s", what);
    };
    for (int i = 0; i < g.n_obstacles; ++i) shrink(g.obstacles[i].b, g.obstacles[i].what, g.obstacles[i].strict);
    for (const Row& o : g.rows)
        if (&o != &r && o.widget && o.last.valid() && f - o.last_frame <= kRowFresh) shrink(o.last.scaled(o.ax, o.ay, o.k), "another prompt row", true);
    r.k = std::max(1.f, k);
    const uint32_t screen = g.screen.load(std::memory_order_relaxed);
    if (r.last_screen == screen && (screen != r.logged_screen || std::fabs(r.k - r.logged_k) > 0.01f)) {
        r.logged_screen = screen;
        r.logged_k = r.k;
        NXLOG_I(kTag, "prompt scale: row of widget 0x%llx at %.0f,%.0f..%.0f,%.0f, anchor %.0f,%.0f (%s, %s): scale %.2f of %.2f%s%s",
                static_cast<unsigned long long>(r.widget), b.x0, b.y0, b.x1, b.y1, r.ax, r.ay,
                r.ax == b.x1 ? "right" : r.ax == b.x0 ? "left" : "centre", r.ay == b.y1 ? "bottom" : "top", r.k, want,
                *r.why ? ", bounded by " : "", r.why);
    }
}

bool window_name(uint64_t pane) {
    const uint64_t n = rd<uint64_t>(pane + layout::kPaneName);
    return ok(n, 4) && menu_picture::head_is(reinterpret_cast<const char*>(n), layout::kHeadWindow);
}

// The pane's matrix scaled for the row this frame (once a frame; the game's own kept as its base). False when it cannot be read.
bool scale(uint64_t pane, const Row& r, uint32_t f, Mat** out) {
    const uint64_t mp = rd<uint64_t>(pane + layout::kPaneWorld);
    if (!ok(mp, 64)) return false;
    Mat* m = mat_of(pane, f);
    if (!m) {
        static bool logged = false;
        if (!logged) NXLOG_W(kTag, "prompt scale: every matrix slot (%d) is in use this frame: a prompt pane is left at its own size", kMats);
        logged = true;
        return false;
    }
    *out = m;
    float* cur = reinterpret_cast<float*>(mp);
    const bool ours = m->pane == pane && m->mp == mp && std::memcmp(cur, m->wrote, sizeof m->wrote) == 0;
    if (ours && m->frame == f) return true;   // done this frame (an ancestor of an earlier pane)
    if (!ours) std::memcpy(m->base, cur, sizeof m->base);
    if (m->pane != pane) {
        m->window = window_name(pane);
        m->text = rd<uint8_t>(pane + layout::kPaneKind) == layout::kTextPane;
    }
    m->pane = pane;
    m->mp = mp;
    m->frame = f;
    const float s = play_ui_layout_scale(), k = r.k;
    m->k = k;
    m->wx = (r.ax - kCanvasW * 0.5f) * s;
    m->wy = (kCanvasH * 0.5f - r.ay) * s;
    float t[16];
    std::memcpy(t, m->base, sizeof t);
    // A text pane keeps its axes: the text draw takes its glyphs' size from the font size and its spacing (scaled here instead), and
    // its pen steps through the matrix (desk shots: scaled axes spread the letters k times apart at about the same size).
    if (k != 1.f) {
        if (!m->text)
            for (int i : {0, 1, 4, 5}) t[i] *= k;
        t[12] = m->wx + k * (t[12] - m->wx);
        t[13] = m->wy + k * (t[13] - m->wy);
    }
    if (k != 1.f || ours) std::memcpy(cur, t, sizeof t);   // at 1: ours (a scale missed by the restore) goes back to the base
    if (k != 1.f) {
        if (m->window) g.windows.store(true, std::memory_order_relaxed);
        g.n_panes.fetch_add(1, std::memory_order_relaxed);
        if (m->text) g.n_texts.fetch_add(1, std::memory_order_relaxed);
    }
    std::memcpy(m->wrote, t, sizeof t);
    if (m->text) {
        float fc[3], fw[3];
        for (int i = 0; i < 3; ++i) fc[i] = rd<float>(pane + kTextFields[i]);
        const bool fours = std::memcmp(fc, m->fwrote, sizeof fc) == 0;
        if (!fours) std::memcpy(m->fbase, fc, sizeof fc);   // the game's own (ours still there: the base)
        for (int i = 0; i < 3; ++i) {
            fw[i] = m->fbase[i] * k;
            if (k != 1.f || fours) guest::wr<float>(pane + kTextFields[i], fw[i]);   // at 1: ours back to the base
        }
        std::memcpy(m->fwrote, k != 1.f ? fw : m->fbase, sizeof fw);
    }
    return true;
}

int hook_draw(::Ctx* c, uint64_t, void* user) {
    if (!touch_mode::visuals() || g.photo.load(std::memory_order_relaxed)) return 0;
    const uint64_t pane = c->x[reinterpret_cast<uintptr_t>(user)];
    if (!pane) return 0;
    const uint64_t lay = rd<uint64_t>(pane + layout::kPaneLayout);
    const uint64_t widget = lay ? widget_of(lay) : 0;
    if (!widget) return 0;
    std::lock_guard<std::mutex> lock(g.m);
    if (!touch_mode::visuals()) return 0;   // again under the lock: a draw stalled past the restore tail writes nothing
    const uint32_t f = g.frame.load(std::memory_order_relaxed);   // under the lock: the game frame's restore and its step are one
    Row& r = row_of(widget);
    if (r.frame != f) roll(r, f);
    Mat* own = nullptr;
    if (!scale(pane, r, f, &own)) return 0;
    for (uint64_t q = rd<uint64_t>(pane + layout::kPaneParent), d = 0; q && d < 8 && rd<uint64_t>(q + layout::kPaneLayout) == lay; ++d) {
        Mat* m = nullptr;
        if (!scale(q, r, f, &m)) break;
        q = rd<uint64_t>(q + layout::kPaneParent);
    }
    // the row's union: its pills and glyphs as the game placed them (not grouping panes, layout::kHeadGroupAny, not texts)
    const uint64_t n = rd<uint64_t>(pane + layout::kPaneName);
    const bool null_pane = ok(n, 4) && menu_picture::head_is(reinterpret_cast<const char*>(n), layout::kHeadGroupAny);
    Pane p;
    if (!null_pane && rd<uint8_t>(pane + layout::kPaneKind) != layout::kTextPane && menu_picture::pane_drawn_shown(pane) &&
        menu_picture::rect_of(pane, own->base, &p)) {
        r.acc.add(p);
        r.acc_screen = g.screen.load(std::memory_order_relaxed);
    }
    return 0;
}

// A window pane's quad (the pill): nine quads, one per part of its 3 x 3 grid (layout::kWindowParts), each in the window's units but
// about its own origin: the box's left edge, centre or right edge by column, top, middle or bottom by row (main thread, from the
// matrix of the update, the game's own: desk probe). Scaled about the row's anchor a (in the window's units): a point p =
// o + v goes to a + k (p - a), so v' = k v + (k - 1) (o - a). The matrix is the kept base: the main thread may build the quads while
// a worker's scaled matrix is still in place.
int hook_quad(::Ctx* c, uint64_t addr, void*) {
    if (!touch_mode::visuals() || !g.windows.load(std::memory_order_relaxed)) return 0;   // outside mode 2: the game's own quads at once
    const uint64_t base = addr - layout::kQuadGeometry;
    if (rd<uint64_t>(c->x[29] + layout::kQuadReturn) != base + layout::kWindowQuadReturn) return 0;
    const uint64_t draw = rd<uint64_t>(c->x[31] + layout::kQuadWindowDraw);
    const uint64_t part = ok(draw + layout::kDrawPane, 8) ? rd<uint64_t>(draw + layout::kDrawPane) : 0;
    std::lock_guard<std::mutex> lock(g.m);
    const uint32_t f = g.frame.load(std::memory_order_relaxed);
    for (const Mat& m : g.mats) {
        if (!m.window || f - m.frame > 2 || m.k == 1.f || part < m.pane + layout::kWindowParts) continue;
        const uint64_t off = part - m.pane - layout::kWindowParts;
        if (off >= 9 * layout::kWindowPartStride) continue;
        if (off % layout::kWindowPartStride) return 0;
        const int i = static_cast<int>(off / layout::kWindowPartStride);
        const float* t = m.base;   // the update's matrix, the game's own: the draw's scaled one may still be in place on this thread
        if (!(std::fabs(t[0]) > 1e-4f) || !(std::fabs(t[5]) > 1e-4f)) return 0;
        const uint32_t size = rd<uint32_t>(m.pane + layout::kPaneSize);
        const uint8_t anchor = rd<uint8_t>(m.pane + layout::kPaneAnchor);
        const float w = static_cast<float>(size & 0xffff), h = static_cast<float>(size >> 16);
        const int ah = anchor >> 4, av = anchor & 0xf;
        const float bx = ah == 0 ? w * 0.5f : ah == 2 ? -w * 0.5f : 0.f, by = av == 0 ? -h * 0.5f : av == 2 ? h * 0.5f : 0.f;   // the box's centre
        const float ox = bx + (i / 3 - 1) * w * 0.5f, oy = by + (1 - i % 3) * h * 0.5f;
        const float axu = (m.wx - t[12]) / t[0], ayu = (m.wy - t[13]) / t[5];
        const float k = m.k;
        c->v[0].f32[0] *= k;
        c->v[1].f32[0] *= k;
        c->v[2].f32[0] = k * c->v[2].f32[0] + (k - 1.f) * (ox - axu);
        c->v[3].f32[0] = k * c->v[3].f32[0] + (k - 1.f) * (oy - ayu);
        g.n_quads.fetch_add(1, std::memory_order_relaxed);
        return 0;
    }
    return 0;
}

// Game thread, before the frame's update: the game's own matrices and text sizes back wherever ours is still in place, whatever frame
// wrote it (a draw that missed its frame's restore must not leave a scaled parent for the update, nor a scaled value that the next
// draw takes as the base: scaling never compounds and never outlives a change to 100 % or the end of mode 2), then a new frame.
void game_frame(::Ctx*) {
    if (touch_mode::visuals()) g.tail = kTailFrames;
    else if (!g.tail) return;   // outside mode 2: nothing to restore once the frames after its end have run
    else --g.tail;
    std::lock_guard<std::mutex> lock(g.m);
    const uint32_t f = g.frame.load(std::memory_order_relaxed);
    for (Mat& m : g.mats) {
        if (!m.pane || !ok(m.mp, 64)) continue;
        float* cur = reinterpret_cast<float*>(m.mp);
        if (std::memcmp(m.wrote, m.base, sizeof m.base) != 0 && std::memcmp(cur, m.wrote, sizeof m.wrote) == 0) {
            std::memcpy(cur, m.base, sizeof m.base);
            std::memcpy(m.wrote, m.base, sizeof m.base);
        }
        for (int i = 0; m.text && i < 3; ++i)
            if (m.fwrote[i] != m.fbase[i] && rd<float>(m.pane + kTextFields[i]) == m.fwrote[i]) {
                guest::wr<float>(m.pane + kTextFields[i], m.fbase[i]);
                m.fwrote[i] = m.fbase[i];
            }
    }
    bool windows = false;
    for (const Mat& m : g.mats) windows = windows || (m.window && m.k != 1.f && f + 1 - m.frame <= 2);
    g.windows.store(windows, std::memory_order_relaxed);
    const screens::Top top = screens::top(g.base, 0);
    const bool photo = top.kind == screens::Kind::Photo || play_photo_live();
    g.photo.store(photo, std::memory_order_relaxed);
    if (photo != g.photo_logged && touch_mode::visuals()) NXLOG_I(kTag, "prompt scale: %s", photo ? "off in photo mode" : "on again (photo mode left)");
    g.photo_logged = photo;
    if (top.screen != g.top_screen || static_cast<int>(top.kind) != g.top_kind) {
        g.top_screen = top.screen;
        g.top_kind = static_cast<int>(top.kind);
        g.screen.fetch_add(1, std::memory_order_relaxed);
    }
    g.frame.store(f + 1, std::memory_order_relaxed);
}

bool is_pill(const Pane& p) { return menu_picture::head_is(p.name, layout::kHeadKeyGuidePill); }

// Main thread: a key guide part drawn with no fill reported (a layout of the picture with a key guide pill and a kNameFrame frame)
// joins the row of a recorded part whose frame shares its line, and is logged once. The recorded frames are drawn scaled about the
// row's anchor, which keeps their bottom (a row in the lower half) or top: the same bottom or top within 8 px.
void adopt(const menu_picture::Picture& pic) {
    for (size_t li = 0; li < pic.layouts.size(); ++li) {
        const menu_picture::Layout& L = pic.layouts[li];
        if (widget_of(L.ptr)) continue;
        const Pane* frame = nullptr;
        bool pill = false;
        for (const Pane& p : pic.panes) {
            if (p.lay != static_cast<int>(li)) continue;
            if (name_hash(p.name) == layout::kNameFrame) frame = &p;
            pill = pill || is_pill(p);
        }
        if (!frame || !pill) continue;
        for (const Pane& p : pic.panes) {
            if (p.lay < 0 || name_hash(p.name) != layout::kNameFrame || (std::fabs(p.y1 - frame->y1) > 8.f && std::fabs(p.y0 - frame->y0) > 8.f)) continue;
            const uint64_t w = widget_of(pic.layouts[static_cast<size_t>(p.lay)].ptr);
            if (!w) continue;
            record(L.ptr, w);
            NXLOG_I(kTag, "prompt scale: a key guide part with no fill reported (frame %.0f,%.0f..%.0f,%.0f) joins the row of widget 0x%llx",
                    frame->x0, frame->y0, frame->x1, frame->y1, static_cast<unsigned long long>(w));
            break;
        }
    }
}

// Main thread: the Settings row (Prompt Size) is live; the obstacles from the kept picture and the own controls.
void frame(bool, double, play::GameFrame*) {
    if (!touch_mode::visuals()) return;
    if (const uint32_t gen = settings::generation(); gen != g.gen) {   // read again on mode 2's first frame (gen kept from the last)
        g.gen = gen;
        const int pct = settings::get_int(settings::Key::TouchPromptSize);
        if (g.want.exchange(pct / 100.f, std::memory_order_relaxed) != pct / 100.f) NXLOG_I(kTag, "prompt scale: Prompt Size %d%%", pct);
    }
    Obstacle ob[kObstacles];
    int n = 0;
    const auto add = [&](float x0, float y0, float x1, float y1, const char* what, bool strict = true) {
        if (n >= kObstacles) return;
        ob[n].b = {x0, y0, x1, y1};
        ob[n].strict = strict;
        std::snprintf(ob[n++].what, sizeof ob[0].what, "%s", what);
    };
    float r[4];
    if (touch_map::world_rect(touch_map::WorldPart::MoveHud, r)) add(r[0], r[1], r[2], r[3], "the move HUD");
    if (touch_map::world_rect(touch_map::WorldPart::Pouch, r)) add(r[0] + kSlotInset, r[1] + kSlotInset, r[2] - kSlotInset, r[3] - kSlotInset, "the pouch");
    float own[size_t(touch_controls::Id::kCount)][4];
    for (size_t i = 0, c = touch_controls::canvas_rects(own, size_t(touch_controls::Id::kCount)); i < c; ++i)
        add(own[i][0], own[i][1], own[i][2], own[i][3], "an own control");
    const int fixed = n;
    if (menu_picture::age_ms() >= 0) {
        const menu_picture::Picture& pic = menu_picture::picture();
        adopt(pic);
        for (const Pane& p : pic.panes)
            if (p.area() < kPanelArea && !menu_picture::head_is(p.name, layout::kHeadGroupAny) && p.lay >= 0 && static_cast<size_t>(p.lay) < pic.layouts.size() &&
                !widget_of(pic.layouts[static_cast<size_t>(p.lay)].ptr))
                add(p.x0, p.y0, p.x1, p.y1, p.name, false);
    }
    const uint32_t screen = g.screen.load(std::memory_order_relaxed);
    if (screen != g.obstacles_logged && menu_picture::age_ms() >= 0) {   // once per screen, from its first kept picture
        g.obstacles_logged = screen;
        char line[512] = "";
        size_t at = 0;
        for (int i = 0; i < fixed && at + 64 < sizeof line; ++i)
            at += static_cast<size_t>(std::snprintf(line + at, sizeof line - at, "; %s %.0f,%.0f..%.0f,%.0f", ob[i].what, ob[i].b.x0, ob[i].b.y0, ob[i].b.x1, ob[i].b.y1));
        NXLOG_I(kTag, "prompt scale: obstacles on this screen: %d screen panes%s%s", n - fixed, n == kObstacles ? " (list full)" : "", line);
    }
    std::lock_guard<std::mutex> lock(g.m);
    std::copy(ob, ob + n, g.obstacles);
    g.n_obstacles = n;
}

void status_text(char* buf, size_t n) {
    if (!touch_mode::visuals()) return;   // the line as before outside mode 2
    std::snprintf(buf, n, " prompt_scale=%.2f prompt_panes=%llu prompt_texts=%llu prompt_quads=%llu", g.want.load(),
                  static_cast<unsigned long long>(g.n_panes.load()), static_cast<unsigned long long>(g.n_texts.load()),
                  static_cast<unsigned long long>(g.n_quads.load()));
}

void install(const FeatureInstall& in) {
    g.base = in.base;
    key_guide::add({.name = "prompt scale", .part_filled = &part_filled});
    for (const layout::DrawSite& d : layout::kDrawSites)
        in.hooks.add_mid(in.base + d.off, &hook_draw, reinterpret_cast<void*>(static_cast<uintptr_t>(d.reg)));
    in.hooks.add_mid(in.base + layout::kQuadGeometry, &hook_quad);
}

}  // namespace

float scale_of(uint64_t pane) {
    if (!touch_mode::visuals()) return 1.f;   // mode 1 reads the game's own sizes at once after mode 2
    std::lock_guard<std::mutex> lock(g.m);
    const uint32_t f = g.frame.load(std::memory_order_relaxed);
    for (const Mat& m : g.mats)
        if (m.pane == pane) return f - m.frame <= kRowFresh ? m.k : 1.f;
    return 1.f;
}

const Feature kPromptScaleFeature = {.name = "prompt_scale", .install = &install, .frame = &frame, .game_frame = &game_frame,
                                     .status_text = &status_text};

}  // namespace nxrt::games::pkp::prompt_scale
