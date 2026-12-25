// SPDX-License-Identifier: GPL-3.0-or-later
// Game layer, native touch: the carried item follows the finger (pkp_touch_drag.h).
// The carried stack is its own layout (layout::kLayDragItem: its frame kNameFrame, a tile, the icon kNameDragIcon and the
// count kNameDragCount), drawn by the bag above the right of the cursor's slot (a phone run 2026-11-30, Swap on a slot). The main thread finds
// its root pane in the kept picture and publishes where the icon's centre should be; the quad hook moves every quad of a pane under
// that root by the root's distance from there, in each pane's own units (its world matrix's scale; the matrix holds the layout scale,
// as menu_scan.cpp's rect_from reads it). The root's own world matrix is the game's (the quads move, not the panes), so the offset is
// measured afresh every frame and the picture keeps the stack where the game puts it. The count is a text pane, whose quads are not
// built there: its world matrix's translation is moved instead, from the quad hook of the stack's other panes, which the bag draws
// before it (a phone run 2026-11-30: the count stayed behind with the quads alone). The game rewrites that matrix only when the stack
// moves (the count stayed where the finger left it after a drop), and then by the stack's own step, on top of what stands there (a phone
// run 2026-12-25: a stack swapped into the hand kept its count a drag's length away). So the count's place from the root is kept, and
// a value equal to the one written, or a root's step from it, is still ours (nothing adds up); the tick puts it back once the follow ends.
#include "ui/pkp_touch_drag.h"
#include "core/pkp_guest.h"
#include "core/pkp_layout.h"
#include "input/pkp_play.h"
#include "ui/pkp_menu_picture.h"

#include <atomic>
#include <cmath>
#include <cstring>

#include "nxrt/log.h"

namespace nxrt::games::pkp::touch_drag {
namespace {

using guest::ok;
using guest::rd;
using menu_picture::Pane;

constexpr const char* kTag = "touch";
constexpr int kMaxDepth = 6;   // the stack's panes sit at most this far under its root

struct State {
    std::atomic<uint64_t> root{0};      // the carried stack's root pane while it follows, 0 otherwise
    std::atomic<uint64_t> text{0};      // its count's text pane
    float rel_x = 0, rel_y = 0;         // game thread: the count's own translation from the root's
    float wrote_x = 0, wrote_y = 0;     // game thread: the translation written, and the root's at that time
    float root_x = 0, root_y = 0;
    uint64_t wrote_pane = 0, wrote_root = 0;
    std::atomic<float> tx{0}, ty{0};    // where the root's origin should be, canvas pixels
    std::atomic<bool> carrying{false};  // the bag reads "item carried" (game-frame tick)
    bool following = false;             // main thread: the last frame followed
    float ox = 0, oy = 0;               // main thread: the icon's centre from the root's origin, read when the follow starts
};
State g;

// The root of the carried stack in the kept picture, and the offset of its icon's centre from the root's origin (canvas pixels).
bool find_stack(float* ox, float* oy, uint64_t* root, uint64_t* text) {
    const menu_picture::Picture& pic = menu_picture::picture();
    const Pane* r = nullptr;
    const Pane* icon = nullptr;
    *text = 0;
    for (const Pane& p : pic.panes) {
        if (p.lay_id != layout::kLayDragItem) continue;
        const uint32_t h = menu_picture::name_hash(p.name);
        if (h == layout::kNameFrame) r = &p;
        else if (h == layout::kNameDragIcon) icon = &p;
        else if (h == layout::kNameDragCount) *text = p.ptr;
    }
    if (!r || !icon || !ok(r->ptr + layout::kPaneWorld, 8)) return false;
    const uint64_t m = rd<uint64_t>(r->ptr + layout::kPaneWorld);
    if (!ok(m, 64)) return false;
    const float s = play_ui_layout_scale();
    *ox = icon->cx() - (menu_picture::kCanvasW * 0.5f + rd<float>(m + 12 * 4) / s);
    *oy = icon->cy() - (menu_picture::kCanvasH * 0.5f - rd<float>(m + 13 * 4) / s);
    *root = r->ptr;
    return true;
}

// A count's translation (x, y) with its root at (rx, ry) is the one written here, as it was or moved by the game with the root since.
bool still_ours(float x, float y, float rx, float ry) {
    const auto near = [](float a, float b) { return std::fabs(a - b) < 0.05f; };
    return (x == g.wrote_x && y == g.wrote_y) ||
           (near(x - g.wrote_x, rx - g.root_x) && near(y - g.wrote_y, ry - g.root_y));
}

// The quad builder (layout::kQuadGeometry): s2 / s3 are the quad's centre in its pane's units.
int hook_quad(::Ctx* c, uint64_t addr, void*) {
    const uint64_t root = g.root.load(std::memory_order_acquire);
    if (!root || !g.carrying.load(std::memory_order_relaxed)) return 0;
    const uint64_t base = addr - layout::kQuadGeometry;
    if (rd<uint64_t>(c->x[29] + layout::kQuadReturn) != base + layout::kPictureQuadReturn) return 0;
    const uint64_t draw = rd<uint64_t>(c->x[31] + layout::kQuadPictureDraw);
    const uint64_t pane = ok(draw + layout::kDrawPane, 8) ? rd<uint64_t>(draw + layout::kDrawPane) : 0;
    uint64_t p = pane;
    for (int k = 0; p && p != root && k < kMaxDepth; ++k) p = ok(p + layout::kPaneParent, 8) ? rd<uint64_t>(p + layout::kPaneParent) : 0;
    if (!pane || p != root) return 0;
    const uint64_t rm = ok(root + layout::kPaneWorld, 8) ? rd<uint64_t>(root + layout::kPaneWorld) : 0;
    const uint64_t pm = ok(pane + layout::kPaneWorld, 8) ? rd<uint64_t>(pane + layout::kPaneWorld) : 0;
    if (!ok(rm, 64) || !ok(pm, 64)) return 0;
    const float s = play_ui_layout_scale();
    const float m0 = rd<float>(pm), m5 = rd<float>(pm + 5 * 4);
    if (!(std::fabs(m0) > 1e-4f) || !(std::fabs(m5) > 1e-4f)) return 0;
    const float dx = g.tx.load(std::memory_order_relaxed) - (menu_picture::kCanvasW * 0.5f + rd<float>(rm + 12 * 4) / s);
    const float dy = g.ty.load(std::memory_order_relaxed) - (menu_picture::kCanvasH * 0.5f - rd<float>(rm + 13 * 4) / s);
    c->v[2].f32[0] += dx * s / m0;    // canvas x right = layout x right
    c->v[3].f32[0] -= dy * s / m5;    // canvas y down = layout y up
    // the count: its translation moved by the same distance (layout units)
    const uint64_t text = g.text.load(std::memory_order_relaxed);
    const uint64_t tm = text && ok(text + layout::kPaneWorld, 8) ? rd<uint64_t>(text + layout::kPaneWorld) : 0;
    if (!ok(tm, 64)) return 0;
    const float x = rd<float>(tm + 12 * 4), y = rd<float>(tm + 13 * 4);
    const float rx = rd<float>(rm + 12 * 4), ry = rd<float>(rm + 13 * 4);
    if (text != g.wrote_pane || root != g.wrote_root || !still_ours(x, y, rx, ry)) {   // the game's own (rewritten, or a new pane)
        g.rel_x = x - rx;
        g.rel_y = y - ry;
    }
    g.wrote_pane = text;
    g.wrote_root = root;
    g.root_x = rx;
    g.root_y = ry;
    g.wrote_x = rx + g.rel_x + dx * s;
    g.wrote_y = ry + g.rel_y - dy * s;
    guest::wr<float>(tm + 12 * 4, g.wrote_x);
    guest::wr<float>(tm + 13 * 4, g.wrote_y);
    return 0;
}

}  // namespace

void install(const FeatureInstall& in) {
    g.root.store(0);
    g.carrying.store(false);
    g.following = false;
    in.hooks.add_mid(in.base + layout::kQuadGeometry, &hook_quad);
}

void remove() {
    g.root.store(0);
    g.following = false;
}

void follow(float x, float y) {
    // the offset is read once, from a picture of the stack where the game draws it (the kept picture may show it moved later)
    float ox, oy;
    uint64_t root, text;
    if (!find_stack(&ox, &oy, &root, &text)) {
        stop();
        return;
    }
    if (!g.following) {
        g.ox = ox;
        g.oy = oy;
    }
    g.tx.store(x - g.ox, std::memory_order_relaxed);
    g.ty.store(y - g.oy, std::memory_order_relaxed);
    g.text.store(text, std::memory_order_relaxed);
    g.root.store(root, std::memory_order_release);
    if (!g.following) NXLOG_D(kTag, "menu touch: the carried stack follows the finger (%.0f, %.0f)", x, y);
    g.following = true;
}

void stop() {
    g.root.store(0, std::memory_order_release);
    if (g.following) NXLOG_D(kTag, "menu touch: the carried stack is back where the game draws it");
    g.following = false;
}

void tick(bool carrying) {
    g.carrying.store(carrying, std::memory_order_relaxed);
    if (g.root.load(std::memory_order_acquire) && carrying) return;
    if (!g.wrote_pane) return;   // the count's own translation back, unless the game has written its own since
    const uint64_t tm = ok(g.wrote_pane + layout::kPaneWorld, 8) ? rd<uint64_t>(g.wrote_pane + layout::kPaneWorld) : 0;
    const uint64_t rm = ok(g.wrote_root + layout::kPaneWorld, 8) ? rd<uint64_t>(g.wrote_root + layout::kPaneWorld) : 0;
    if (ok(tm, 64) && ok(rm, 64)) {
        const float rx = rd<float>(rm + 12 * 4), ry = rd<float>(rm + 13 * 4);
        if (still_ours(rd<float>(tm + 12 * 4), rd<float>(tm + 13 * 4), rx, ry)) {
            guest::wr<float>(tm + 12 * 4, rx + g.rel_x);
            guest::wr<float>(tm + 13 * 4, ry + g.rel_y);
        }
    }
    g.wrote_pane = 0;
}

}  // namespace nxrt::games::pkp::touch_drag
