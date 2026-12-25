// SPDX-License-Identifier: GPL-3.0-or-later
// Game layer, native touch: the touch map's prompts (pkp_touch_map.h): which button each key guide part stands for, recorded by part
// layout when the game fills the part (key guide client, guest thread; the parts themselves are panes of the kept picture), the
// prompts, page buttons and the screens' own buttons under a point, their thumb margins, and the prompt glyphs.
#include "ui/pkp_touch_map_internal.h"
#include "core/pkp_guest.h"
#include "core/pkp_layout.h"
#include "input/pkp_touch_mode.h"
#include "ui/pkp_cross_guide.h"
#include "ui/pkp_key_guide.h"
#include "ui/pkp_prompt_scale.h"

#include <cmath>
#include <memory>

#include "nxrt/log.h"

namespace nxrt::games::pkp::touch_map {
namespace detail {

using guest::ok;
using guest::rd;

// Key guide client (guest thread): the part's row holds its action; the action's button is what the prompt stands for. It runs before
// the clients that edit a part (title, sort, craft, save now: later in the registry), so it records the game's own button.
void part_filled(::Ctx* c, const key_guide::Part& p) {
    key_guide::Record rec;
    const uint64_t im = guest::deref(g.base + layout::kInputMgr);
    if (!key_guide::record(p.row, &rec) || !im || !ok(im + layout::kActionButtons, 16)) return;
    const uint16_t action = rec.action, label = rec.label;
    const bool hold = std::find(std::begin(layout::kGuideHoldLabels), std::end(layout::kGuideHoldLabels), label) != std::end(layout::kGuideHoldLabels);
    const uint64_t b = rd<uint64_t>(im + layout::kActionButtons), e = rd<uint64_t>(im + layout::kActionButtons + 8);
    const int button = b && e >= b && action < (e - b) / 4 && ok(b + action * 4ull, 4) ? rd<uint8_t>(b + action * 4ull) : -1;
    const uint64_t lay = key_guide::layout_of(c, p);
    if (!lay) return;
    const std::shared_ptr<const std::vector<uint64_t>> drawn = menu_picture::drawn_layouts();
    const auto is_drawn = [&drawn](uint64_t l) { return std::binary_search(drawn->begin(), drawn->end(), l); };
    const auto now = std::chrono::steady_clock::now();
    std::lock_guard<std::mutex> lock(g.m);
    if (g.full && !is_drawn(g.full_layout)) {
        g.full = false;
        NXLOG_I(kTag, "touch map: the prompt part whose fill was dropped is no longer drawn: A no longer blocked for it");
    }
#if NXRT_TESTTOOLS
    const size_t guides_cap = g.guides_cap, widgets_cap = g.widgets_cap;
#else
    constexpr size_t guides_cap = kGuides, widgets_cap = kWidgets;
#endif
    Guide* const gb = g.guides;
    Guide* const ge = g.guides + guides_cap;
    WidgetPass* const pb = g.passes;
    WidgetPass* const pe = g.passes + widgets_cap;
    const auto widget_drawn = [&](uint64_t w) { return std::any_of(gb, ge, [&](const Guide& gd) { return gd.widget == w && is_drawn(gd.layout); }); };
    // the record for this layout, else a free slot, else the oldest record whose layout is not drawn
    Guide* gd = std::find_if(gb, ge, [lay](const Guide& r) { return r.layout == lay; });
    if (gd == ge) gd = std::find_if(gb, ge, [](const Guide& r) { return r.layout == 0; });
    if (gd == ge)
        for (Guide* r = gb; r != ge; ++r)
            if (!is_drawn(r->layout) && (gd == ge || r->seq < gd->seq)) gd = r;
    WidgetPass* wp = std::find_if(pb, pe, [&p](const WidgetPass& w) { return w.widget == p.widget; });
    if (wp == pe) wp = std::find_if(pb, pe, [](const WidgetPass& w) { return w.widget == 0; });
    if (wp == pe)
        for (WidgetPass* w = pb; w != pe; ++w)
            if (!widget_drawn(w->widget) && (wp == pe || w->at < wp->at)) wp = w;
    if (gd == ge || wp == pe) {   // not expected at 64 / 8: a screen draws six parts of one widget
        if (!g.full) NXLOG_W(kTag, "touch map: every prompt record or widget slot holds a drawn part, a fill is not recorded (A blocked meanwhile)");
        if (!g.full) g.full_layout = lay;   // one episode: until this part is recorded or gone
        g.full = true;
        return;
    }
    if (g.full && lay == g.full_layout) {
        g.full = false;
        NXLOG_I(kTag, "touch map: the dropped prompt part is recorded now");
    }
    if (wp->widget != p.widget) *wp = {p.widget, ++g.pass, 0, now};
    else if (now - wp->at > kPassNs) *wp = {p.widget, ++g.pass, wp->pass, now};
    wp->at = now;
    const uint32_t tick = g.ticks.load(std::memory_order_relaxed);
    const auto run = gd->layout == lay && tick - gd->tick <= kRunTicks ? gd->run : now;
    *gd = {lay, p.widget, ++g.seq, wp->pass, action, button, hold, label, now, run, tick};
}

// The top screen may show the L / R header parts (layout::kNameHeaderL / R; Requests, DLC, Settings, Tips, the
// Pokedex and the other unmapped screens). Not the kinds that never draw them: a closing screen's header still draws for its close
// animation after the stack has popped it (Requests closing over the main menu), and the bag has its own page buttons.
bool header_kind(Kind kind) {
    return kind != Kind::None && kind != Kind::Bag && kind != Kind::MainMenu && kind != Kind::Talk && kind != Kind::Title;
}

// A page button of the top screen: the bag's two (layout::kHeadBagPage: L left of the centre, R right of it), a Pokedex entry's
// detail page's own L / R (kNameDexPageL / R, its three tabs), and the header parts
// on a header kind (the Settings header is one: without the rule it read Unmapped and took no tap). On an unmapped kind only when the screen under
// it cannot draw the header (Settings over the main menu): the picture holds no screen identity per part, so a header drawn by the
// screen underneath (an unmapped page opened over Requests) cannot be told from the top screen's own and takes no tap.
Act page_button(const Pane& p, const Screen& sc) {
    if (sc.kind == Kind::Bag && head_is(p.name, layout::kHeadBagPage))
        return p.cx() < menu_picture::kCanvasW * 0.5f ? Act::BtnL : Act::BtnR;
    if (sc.kind == Kind::Dex && sc.list_kind != select::List::Dex) {
        if (name_hash(p.name) == layout::kNameDexPageL) return Act::BtnL;
        if (name_hash(p.name) == layout::kNameDexPageR) return Act::BtnR;
    }
    if (!header_kind(sc.kind) || (sc.kind != Kind::Requests && sc.kind != Kind::Dlc && sc.lower_header))   // the kinds once unmapped too
        return Act::None;
    const uint32_t h = name_hash(p.name);
    if (h == layout::kNameHeaderL) return Act::BtnL;
    if (h == layout::kNameHeaderR) return Act::BtnR;
    return Act::None;
}

void set_pane(Where* w, const Pane& p) {
    w->pane = p.ptr;
    w->x0 = p.x0; w->y0 = p.y0; w->x1 = p.x1; w->y1 = p.y1;
}

// The drawn shape of a prompt or page button (Where x0..y1, the press highlight's rectangle), from the panes of its layout instance:
// - a key guide part's pill (layout::kHeadKeyGuidePill), drawn kPillMargin inside its pane (the window sprite's transparent edge: drawn
//   775..1087 x 1013..1066 of the pane's 766..1096 x 1003..1075, a phone shot); its frame (kNameFrame) is as wide as the
//   longest text the part may hold, wider than the pill;
// - else its button icon (kHeadKeyGlyph / kHeadKeyGlyphWide: the world's prompt list draws no pill, only the icon and a text whose drawn
//   width is not known; a page button's pane is larger than its drawn key: the Pokedex entry's 'R' 854..986 x 190..274 draws at
//   872..924 x 208..244);
// - else the pane itself.
// A pill drawn larger (ui/pkp_prompt_scale.h, mode 2) has its edge that many times wider.
// Returns whether the shape is a pill.
constexpr float kPillMargin = 9.f;
bool set_shape(Where* w, const Pane& part, const std::vector<Pane>& panes) {
    const Pane* icon = nullptr;
    for (const Pane& q : panes) {
        if (q.lay != part.lay || q.lay < 0) continue;
        if (head_is(q.name, layout::kHeadKeyGuidePill)) {
            const float e = kPillMargin * prompt_scale::scale_of(q.ptr);
            w->x0 = q.x0 + e; w->y0 = q.y0 + e; w->x1 = q.x1 - e; w->y1 = q.y1 - e;
            return true;
        }
        if (!icon && (head_is(q.name, layout::kHeadKeyGlyph) || head_is(q.name, layout::kHeadKeyGlyphWide))) icon = &q;
    }
    if (icon) { w->x0 = icon->x0; w->y0 = icon->y0; w->x1 = icon->x1; w->y1 = icon->y1; }
    return false;
}

// A storage box with pages of its own (a big box) draws its own L / R buttons in its grid layout (layout::kHeadBoxPage);
// a standard box has none, and the game pages the bag whichever panel the cursor is in.
// Logs at Info once per box screen and answer: a big box whose L / R panes are not found reads as a standard box (its own page
// buttons and page swipes into the box are then off), and the log line tells the two apart in a tester log.
bool paged_box(const std::vector<Pane>& panes, uint64_t screen) {
    const bool paged = std::any_of(panes.begin(), panes.end(), [](const Pane& p) { return p.lay_id == layout::kLayBoxGrid && (head_is(p.name, layout::kHeadBoxPage) || head_is(p.name, layout::kHeadBoxPageInner)); });
    static uint64_t last_screen = 0;
    static int last = -1;
    if (screen != last_screen || static_cast<int>(paged) != last)
        NXLOG_I(kTag, "touch map: storage box: its own page buttons %s", paged ? "found (a big box)" : "not found (a standard box, or a big box whose L / R are not known: no page buttons by touch)");
    last_screen = screen;
    last = paged;
    return paged;
}

// The page button under the point, from the kept picture.
bool page_button_at(const std::vector<Pane>& panes, const Screen& sc, float px, float py, Where* w) {
    for (const Pane& p : panes) {
        if (!p.contains(px, py)) continue;
        if (const Act a = page_button(p, sc); a != Act::None) {
            w->hit = Hit::PageButton;
            w->act = a;
            // with a storage box open the game gives L / R to the panel the cursor is in: whose buttons these are
            // (both panels' buttons are instances of the same L / R part layouts: the box's sit above the bag's grid)
            if (sc.kind == Kind::Bag && sc.grid_first == layout::kBoxPageSlots && paged_box(panes, sc.screen)) {
                float bag_top = 1e9f;
                for (const Pane& q : panes)
                    if (q.lay_id == layout::kLayBagGrid) bag_top = std::min(bag_top, q.y0);
                w->box_page = p.cy() < bag_top ? 1 : 2;
            }
            set_pane(w, p);
            set_shape(w, p, panes);
            return true;
        }
    }
    return false;
}

// The prompt under the point, from the kept picture (the key guide parts are in the scanner's pools; a list the game hides is not
// drawn, so not kept). A part's frame (kNameFrame) is as wide as its longest text, so the frames of a row overlap; of the parts whose
// frame holds the point (with a finger's margin), the one whose button icon (kHeadKey) starts closest left of it (the text
// follows its icon); of icons in one column (the world's prompt list: frames 72 px high at a 46 px pitch, so each overlaps the next),
// the frame whose centre is nearest in height (the frame found first would win: a point on Bag's icon read as Focus). A stale
// part (see Guide) is a prompt with act None: a tap on it presses nothing, rather than its old button. One exception: with an item
// in hand (a fresh in-hand prompt) a stale part of the in-hand prompt's own widget is the handy bag row's item prompt, and the in-hand item's
// action is on A (use or place), so it stands for A. Drop (layout::kActionDrop, destructive) takes its own frame only, no finger margin.
bool prompt_at(const std::vector<Pane>& panes, const std::vector<Layout>& layouts, float px, float py, Where* w) {
    const Guides guides;
    const uint64_t hand = guides.in_hand(panes, layouts);
    float best_x = -1e9f, best_d = 1e9f;
    for (const Pane& frame : panes) {
        if (name_hash(frame.name) != layout::kNameFrame) continue;
        if (px < frame.x0 - 12.f || px > frame.x1 + 12.f || py < frame.y0 - 6.f || py > frame.y1 + 6.f) continue;
        const Guide* gd = guides.of(frame, layouts);
        if (!gd) continue;
        const Act act = hand && gd->widget == hand && guides.stale(*gd) ? Act::BtnA : guides.act(*gd);
        // a stale part takes its own rectangle only: through the finger's margin it would read as a grown margin with act None, and a
        // world tap there would press Act::None
        if (act == Act::None && (!guides.stale(*gd) || !frame.contains(px, py))) continue;
        if (gd->action == layout::kActionDrop && !frame.contains(px, py)) continue;   // a destructive prompt: no finger margin
        for (const Pane& icon : panes) {
            if (icon.lay != frame.lay || !head_is(icon.name, layout::kHeadKey)) continue;
            const float d = std::fabs(frame.cy() - py);
            if (icon.x0 > px + 6.f || icon.x0 < best_x - 2.f || (icon.x0 <= best_x + 2.f && d >= best_d)) break;
            best_x = icon.x0;
            best_d = d;
            w->hit = Hit::Prompt;
            w->act = act;
            w->grown = !frame.contains(px, py);   // on the finger's margin round the frame: not the own rectangle (the edge band)
            w->action = gd->action;
            w->hold = gd->hold;
            w->hold_to_sort = gd->label == layout::kGuideHoldToSortLabel;
            set_pane(w, frame);
            set_shape(w, frame, panes);
            w->layout = layouts[static_cast<size_t>(frame.lay)].ptr;   // frame.lay is valid: guides.of found its record
            break;
        }
    }
    return w->hit == Hit::Prompt;
}

// The bag's handy bag display toggle (layout::kLayHandyToggle): no prompt record knows its button (the bag fills it outside the key
// guide hook), so prompt_at never takes it and with no pad mode 2 had no way to the setting. Its drawn pill is the right stick's
// click (the game's Yes / No talk follows). Mode 2 only; its own pill only (it sits inside the bag's panel).
bool handy_toggle_at(const std::vector<Pane>& panes, const Screen& sc, float px, float py, Where* w) {
    if (sc.kind != Kind::Bag || !touch_mode::visuals()) return false;
    for (const Pane& p : panes) {
        if (p.lay_id != layout::kLayHandyToggle || name_hash(p.name) != layout::kNameKeyGuidePill0) continue;
        Where s;
        set_pane(&s, p);
        set_shape(&s, p, panes);
        if (px < s.x0 || px > s.x1 || py < s.y0 || py > s.y1) return false;
        s.target = w->target;
        s.hit = Hit::Prompt;
        s.act = Act::BtnRStick;
        *w = s;
        return true;
    }
    return false;
}

// A thumb-sized hit area for prompts and page buttons (the prompts' own rectangles are too small to hit with a thumb): the
// part's own rectangle (a key guide part's drawn pill, not its frame: the frame is as wide as the longest text the part may hold,
// so a margin built on it reached into the empty space beside the pill, a tap 60 px left of the bag's first prompt pressed Info,
// a desktop test; else the frame or the page button's pane) grown around its centre to at least kThumbH canvas pixels high (about 9 mm on a phone picture 65 mm tall) and
// kThumbW wide, sideways only up to the midpoint to a neighbour in the same row (a tap well beside a box stays outside). The grown
// margin is weaker than anything the player could have aimed at: it counts only after the own rectangles, the entries
// and the page buttons, and only outside every panel (a gap between slots or a title bar stays Nothing); never in the talk window or a
// choice box; a prompt whose button is not known does not grow, nor Drop (layout::kActionDrop: destructive; in mode 2 a hold presses it), and no
// margin reaches over Drop's column. Of the grown areas holding the point the nearest centre wins; Where
// keeps the own rectangle (the highlight) and says `grown`. kMinTapNs applies to a tap through a grown margin, and the edge band takes
// none (input/pkp_touch.cpp, ui/pkp_menu_touch.cpp).
// pages_only: the page buttons alone, inside a common window (the L / R header's 6.6 x 3.7 mm buttons had
// only their own rectangle there): no prompt grows, and a button's margin stops sideways at the drawn panes of its own layout beside it
// whose centre lies within the button's own height (the header's tab label between L and R; not the tab icons above it).
constexpr float kThumbW = 220.f, kThumbH = 150.f;

// What a prompt frame or page button stands for (None: not one, or a prompt whose button is not known).
Act part_act(const Pane& p, const std::vector<Layout>& layouts, const Guides& guides, uint64_t hand, const Screen& sc) {
    if (name_hash(p.name) != layout::kNameFrame) return page_button(p, sc);
    const Guide* gd = guides.of(p, layouts);
    if (!gd) return Act::None;
    return hand && gd->widget == hand && guides.stale(*gd) ? Act::BtnA : guides.act(*gd);
}

bool thumb_at(const std::vector<Pane>& panes, const std::vector<Layout>& layouts, const Guides& guides, const Screen& sc,
              float px, float py, Where* w, bool pages_only) {
    // Drop's column (its drawn shape's width, the row's thumb height) is no prompt's margin: the frames of a row overlap, so a
    // neighbour's grown margin reached over it (a finger 1 mm above Drop pressed Hold to Sort, a desktop test)
    for (const Pane& p : panes) {
        const Guide* gd = name_hash(p.name) == layout::kNameFrame ? guides.of(p, layouts) : nullptr;
        if (!gd || gd->action != layout::kActionDrop) continue;
        Where s;
        set_pane(&s, p);
        set_shape(&s, p, panes);
        if (px >= s.x0 && px <= s.x1 && std::fabs(py - p.cy()) <= std::max(p.y1 - p.y0, kThumbH) * 0.5f) return false;
    }
    const uint64_t hand = guides.in_hand(panes, layouts);
    // the rectangle a part's margin grows from: its pill where it draws one, else its frame / pane
    auto base = [&](const Pane& q) {
        Where r;
        set_pane(&r, q);
        if (!set_shape(&r, q, panes)) set_pane(&r, q);
        return r;
    };
    float best = 1e9f;
    for (const Pane& p : panes) {
        if (pages_only && name_hash(p.name) == layout::kNameFrame) continue;
        const Act act = part_act(p, layouts, guides, hand, sc);
        if (act == Act::None) continue;
        const Guide* gd = name_hash(p.name) == layout::kNameFrame ? guides.of(p, layouts) : nullptr;
        if (gd && gd->action == layout::kActionDrop) continue;   // a destructive prompt never grows
        const Where r = base(p);
        const float cx = (r.x0 + r.x1) * 0.5f, cy = (r.y0 + r.y1) * 0.5f;
        if (std::fabs(py - cy) > std::max(r.y1 - r.y0, kThumbH) * 0.5f) continue;
        float x0 = std::min(r.x0, cx - kThumbW * 0.5f), x1 = std::max(r.x1, cx + kThumbW * 0.5f);
        for (const Pane& n : panes) {   // a neighbour in the same row: the grown margin stops at the midpoint between the centres
            if (&n == &p || part_act(n, layouts, guides, hand, sc) == Act::None) continue;
            const Where nr = base(n);
            const float ncx = (nr.x0 + nr.x1) * 0.5f;
            if (std::fabs((nr.y0 + nr.y1) * 0.5f - cy) > 8.f) continue;
            if (ncx < cx) x0 = std::max(x0, (ncx + cx) * 0.5f);
            else x1 = std::min(x1, (ncx + cx) * 0.5f);
        }
        if (pages_only)
            for (const Pane& q : panes) {   // its own layout's drawn panes beside it in its row (their centre within its height): the tab
                // label 90..150; not the header's tab icons above it (10..100 against R's 85..169: an overlap of 15 px clipped the margin
                // at R's edge on a phone's 16-tab Settings; they take no tap)
                if (q.lay != p.lay || &q == &p || head_is(q.name, layout::kHeadGroup) || q.cy() <= r.y0 || q.cy() >= r.y1) continue;
                if (q.x0 >= r.x1) x1 = std::min(x1, q.x0);
                else if (q.x1 <= r.x0) x0 = std::max(x0, q.x1);
            }
        x0 = std::min(x0, r.x0);
        x1 = std::max(x1, r.x1);
        if (px < x0 || px > x1) continue;
        const float d = std::hypot(cx - px, cy - py);
        if (d >= best) continue;
        best = d;
        w->hit = name_hash(p.name) == layout::kNameFrame ? Hit::Prompt : Hit::PageButton;
        w->act = act;
        w->grown = true;
        set_pane(w, p);
        set_shape(w, p, panes);
        w->hold = gd && gd->hold;
        w->hold_to_sort = gd && gd->label == layout::kGuideHoldToSortLabel;
        w->layout = w->hit == Hit::Prompt ? layouts[static_cast<size_t>(p.lay)].ptr : 0;   // a prompt's part_act found its record
        w->action = gd ? gd->action : 0;
    }
    return best < 1e9f;
}

// The world HUD's move wheel centre under the point: ZR, the button the wheel shows (use the current move). Its sides are not taken:
// the move before / after has no button of its own (d-pad left / right in the world move the handy bag's selection).
bool move_wheel_at(const std::vector<Pane>& panes, float px, float py, Where* w) {
    for (const Pane& p : panes) {
        if (p.lay_id != layout::kLayMoveHud || name_hash(p.name) != layout::kNameMoveCentre || !p.contains(px, py)) continue;
        w->hit = Hit::Prompt;
        w->act = Act::BtnZR;
        set_pane(w, p);
        return true;
    }
    return false;
}

// The world's interaction cross under the point: its body (layout::kNameFrame) or its backdrop under the key and the text. The button is the
// game's own for the cross's action (cross_guide: the pad's places can move the large key), so a tap does what the pad's button does.
bool cross_at(const std::vector<Pane>& panes, float px, float py, Where* w) {
    for (const Pane& p : panes) {
        if (p.lay_id != layout::kLayBubbleCross || !p.contains(px, py)) continue;
        if (name_hash(p.name) != layout::kNameFrame && !head_is(p.name, layout::kHeadCrossBackdrop)) continue;
        const Act a = cross_button();
        if (a == Act::None) return false;
        w->hit = Hit::Prompt;
        w->act = a;
        w->grown = true;   // a tap presses it, a drag from it is the camera (it sits mid-picture where a look-around starts)
        set_pane(w, p);
        // its shape: the pill from the large key to the backdrop's end, drawn 5 px inside them (929..1127 x 766..826 for the key
        // 924..996 x 761..833 and the backdrop's right edge 1132, a phone shot)
        const Pane* key = nullptr;
        const Pane* back = nullptr;
        for (const Pane& q : panes) {
            if (q.lay != p.lay) continue;
            if (head_is(q.name, layout::kHeadKeyGlyphWide) && q.alpha == 255) key = &q;
            if (head_is(q.name, layout::kHeadCrossBackdrop)) back = &q;
        }
        if (key && back) {
            constexpr float kIn = 5.f;
            w->x0 = key->x0 + kIn; w->y0 = key->y0 + kIn; w->x1 = back->x1 - kIn; w->y1 = key->y1 - kIn;
        }
        return true;
    }
    return false;
}

// Photo mode's round buttons (layout::kLayPhotoButtons): the instances with a glyph. The shutter (A) is the one drawn with
// layout::kNamePhotoShutterDisc; the others, right to left, are X (selfie) and Y (frame; hidden while the selfie camera is on). Each
// takes the point on its drawn disc (its largest disc pane), which is also its shape (Where x0..y1).
bool photo_button_at(const std::vector<Pane>& panes, float px, float py, Where* w) {
    constexpr int kMax = 3;   // the glyph buttons: A (shutter), X (selfie), Y (frame); the two small buttons carry no glyph
    const Pane* disc[kMax] = {};
    bool shutter[kMax] = {};
    int n = 0;
    for (const Pane& g : panes) {
        if (g.lay_id != layout::kLayPhotoButtons || !head_is(g.name, layout::kHeadKeyGlyphWide)) continue;
        const Pane* d = nullptr;   // the instance's largest drawn disc
        for (const Pane& p : panes) {
            const uint32_t h = p.lay == g.lay ? name_hash(p.name) : 0;
            if ((h == layout::kNamePhotoDisc || h == layout::kNamePhotoShutterDisc) && (!d || p.area() > d->area())) d = &p;
        }
        if (!d) {   // per tap only: a renamed or new disc pane turns every photo button off, and this line shows it
            NXLOG_I(kTag, "touch map: photo button with no known disc pane (glyph at %.0f,%.0f): photo buttons off", g.cx(), g.cy());
            return false;
        }
        if (n == kMax) return false;
        shutter[n] = name_hash(d->name) == layout::kNamePhotoShutterDisc;
        disc[n++] = d;
    }
    // A first, then the rest right to left
    int order[kMax], m = 0;
    for (int i = 0; i < n; ++i)
        if (shutter[i]) order[m++] = i;
    if (m != 1) return false;
    for (int i = 0; i < n; ++i)
        if (!shutter[i]) order[m++] = i;
    std::sort(order + 1, order + m, [&](int a, int b) { return disc[a]->cx() > disc[b]->cx(); });
    constexpr Act kActs[kMax] = {Act::BtnA, Act::BtnX, Act::BtnY};
    for (int k = 0; k < m; ++k) {
        const Pane* d = disc[order[k]];
        if (!d->contains(px, py)) continue;
        w->hit = Hit::Prompt;
        w->act = kActs[k];
        set_pane(w, *d);
        return true;
    }
    return false;
}

// A push button takes a tap only once its screen has been on top kButtonSettle and a picture kept after that: the buy button sits over the
// Shop cards of row 1 (774..1146 x 743..863 against y 500..808), so a quick second tap on a card, whose first tap opened the detail,
// would buy.
constexpr auto kButtonSettle = std::chrono::milliseconds(300);

// A screen's one push button, its Confirm the A prompt (layout::kLayInputButton: a PC page's button;
// layout::kLayShopBuyButton: the Shop detail's buy button): the point on it is A, when it is the only such button
// drawn (two or more are a list: the walk's).
bool push_button(const Pane& p) {
    return (p.lay_id == layout::kLayInputButton && head_is(p.name, layout::kHeadInputButton)) ||
           (p.lay_id == layout::kLayShopBuyButton && head_is(p.name, layout::kHeadBuyButton));
}
bool input_button_at(const std::vector<Pane>& panes, const Screen& sc, float px, float py, Where* w) {
    const Pane* hit = nullptr;
    int n = 0;
    for (const Pane& p : panes) {
        if (!push_button(p)) continue;
        ++n;
        if (p.contains(px, py)) hit = &p;
    }
    if (!hit || n != 1) return false;
    if (std::chrono::steady_clock::now() < sc.since + kButtonSettle || menu_picture::picture().at < sc.since + kButtonSettle) {
        NXLOG_I(kTag, "touch map: a push button of a screen just opened: no tap yet");
        w->hit = Hit::Nothing;
        return true;
    }
    w->hit = Hit::Prompt;
    w->act = Act::BtnA;
    set_pane(w, *hit);
    w->radius = 1e6f;   // a pill
    return true;
}

}  // namespace detail

using namespace detail;

// The game's button numbers (layout::kActionButtons) -> the play action. 0..3 (the d-pad, order unknown) are left out.
Act act_of_button(int b) {
    switch (b) {
        case 4: return Act::BtnY;
        case 5: return Act::BtnA;
        case 6: return Act::BtnX;
        case 7: return Act::BtnB;
        case 8: return Act::BtnMinus;
        case 9: return Act::BtnPlus;
        case 0xa: return Act::BtnL;
        case 0xb: return Act::BtnR;
        case 0xc: return Act::BtnZL;
        case 0xd: return Act::BtnZR;
        case 0xe: return Act::BtnLStick;
        case 0xf: return Act::BtnRStick;
        default: return Act::None;
    }
}

bool a_on_prompt() {
    const int age = menu_picture::age_ms();
    if (age < 0 || age > kPictureMaxMs) return true;   // no current picture: what is on screen is not known, so no A
    const Guides guides;
    if (guides.full) return true;   // a drawn part's fill was dropped: what it shows is not known
    const menu_picture::Picture& s = menu_picture::picture();
    // A part recorded as A or as the in-hand prompt blocks while fresh, and also while its widget is untracked (not known to be refilled since: an
    // item may still be in hand); only a part its tracked widget refilled without it is known not to be A.
    bool untracked = false;
    for (const Pane& p : s.panes) {
        const Guide* gd = name_hash(p.name) == layout::kNameFrame ? guides.of(p, s.layouts) : nullptr;
        if (!gd || (act_of_button(gd->button) != Act::BtnA && gd->action != layout::kActionPutAway)) continue;
        if (!guides.stale(*gd)) return true;
        untracked = untracked || guides.untracked(*gd);
    }
    if (untracked) NXLOG_D(kTag, "touch map: A or the in-hand prompt on a prompt whose widget is no longer tracked: A blocked");
    return untracked;
}

bool a_prompt_fresh() {
    const int age = menu_picture::age_ms();
    if (age < 0 || age > kPictureMaxMs) return false;
    const Guides guides;
    const menu_picture::Picture& s = menu_picture::picture();
    return std::any_of(s.panes.begin(), s.panes.end(), [&](const Pane& p) {
        const Guide* gd = name_hash(p.name) == layout::kNameFrame ? guides.of(p, s.layouts) : nullptr;
        return gd && !guides.stale(*gd) && (act_of_button(gd->button) == Act::BtnA || gd->action == layout::kActionPutAway);
    });
}

bool prompt_drawn(Act a) {
    const int age = menu_picture::age_ms();
    if (age < 0 || age > kPictureMaxMs) return false;
    const Guides guides;
    const menu_picture::Picture& s = menu_picture::picture();
    return std::any_of(s.panes.begin(), s.panes.end(), [&](const Pane& p) {
        const Guide* gd = name_hash(p.name) == layout::kNameFrame ? guides.of(p, s.layouts) : nullptr;
        return gd && guides.act(*gd) == a;
    });
}

bool action_drawn(uint16_t action, Act a) {
    const int age = menu_picture::age_ms();
    if (age < 0 || age > kPictureMaxMs) return false;
    const Guides guides;
    const menu_picture::Picture& s = menu_picture::picture();
    return std::any_of(s.panes.begin(), s.panes.end(), [&](const Pane& p) {
        const Guide* gd = name_hash(p.name) == layout::kNameFrame ? guides.of(p, s.layouts) : nullptr;
        return gd && gd->action == action && guides.act(*gd) == a;
    });
}

namespace {
// The glyph circles (prompt_glyph's) of the fresh prompts in the current picture whose record passes `want`, at most n; how many.
// labels, lays (optional): each one's key guide label and part layout.
template <class F>
size_t glyphs(F want, float (*out)[3], size_t n, uint16_t* labels = nullptr, uint64_t* lays = nullptr) {
    const int age = menu_picture::age_ms();
    if (age < 0 || age > kPictureMaxMs) return 0;
    const Guides guides;
    const menu_picture::Picture& s = menu_picture::picture();
    size_t k = 0;
    for (const Pane& p : s.panes) {
        if (k == n) break;
        const Guide* gd = name_hash(p.name) == layout::kNameFrame ? guides.of(p, s.layouts) : nullptr;
        if (!gd || !want(*gd) || guides.stale(*gd)) continue;
        if (labels) labels[k] = gd->label;
        if (lays) lays[k] = gd->layout;
        float* c = out[k++];
        Where w;
        set_pane(&w, p);
        set_shape(&w, p, s.panes);
        c[2] = 0.5f * std::min(w.y1 - w.y0, w.x1 - w.x0);
        c[0] = w.x0 + c[2];
        c[1] = 0.5f * (w.y0 + w.y1);
        for (const Pane& q : s.panes)   // the part's button icon: its centre (on a key guide pill a few px right of the pill's end)
            if (q.lay == p.lay && head_is(q.name, layout::kHeadKeyGlyph)) {
                c[0] = q.cx();
                c[1] = q.cy();
                break;
            }
    }
    return k;
}
}  // namespace

bool prompt_glyph(uint16_t action, float c[3]) {
    float out[1][3];
    if (!glyphs([action](const Guide& gd) { return gd.action == action; }, out, 1)) return false;
    std::copy(out[0], out[0] + 3, c);
    return true;
}

size_t hold_glyphs(uint16_t also, float (*c)[3], size_t n) {
    return glyphs([also](const Guide& gd) { return gd.hold || gd.action == also; }, c, n);
}

size_t label_glyphs(float (*c)[3], uint16_t* labels, uint64_t* layouts, size_t n) {
    return glyphs([](const Guide&) { return true; }, c, n, labels, layouts);
}

}  // namespace nxrt::games::pkp::touch_map
