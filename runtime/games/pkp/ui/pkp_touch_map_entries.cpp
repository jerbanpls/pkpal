// SPDX-License-Identifier: GPL-3.0-or-later
// Game layer, native touch: the entry rules of the touch map (pkp_touch_map.h): which entry of its family a pane is, where it takes
// a finger and its drawn shape, the Settings rows' values and sliders, and the lists a vertical drag scrolls.
// Entry rules (every family proven except where marked): bag grid NN -> grid first + NN % 30
// when NN / 30 is the page shown and that is within the grid's range; handy bag row N -> handy first + N within its range (the same
// names: told apart by the layout id; no handy bag: no range, its entries refused); an open storage box's slot NN -> NN, below
// the grid's range; world HUD pouch
// N -> slot N; main menu N -> node N; choice part N -> choice_index; Requests N -> selector 0 index N; DLC tile N -> selector 0 index
// N (selector 1 must be 0 first: the caller's job), DLC button M -> selector 1 index M + 1; Pokedex list cell k (a cursor-flagged
// pane of its layout numbered k) -> the list's index (first row + shift) * columns + k (layout::kDexList), its header tab n -> the
// screen's selector 0 index n (layout::kHeaderTabStem).
#include "ui/pkp_touch_map_internal.h"
#include "core/pkp_guest.h"
#include "core/pkp_layout.h"

#include <cmath>
#include <cstdlib>

#include "nxrt/log.h"

namespace nxrt::games::pkp::touch_map {
namespace detail {

// The PC: its entry buttons layout::kNamePcTopRow (the top row, two) and kNamePcBottomRow (the bottom row,
// three), one per instance of their part layouts (layout::kLayPcTopRow / Bottom); the column is the
// button's place from the left among the row's buttons in the picture (a probe run: two top, three bottom, as the row's
// column selector counts them).
bool pc_entry(const Pane& p, const std::vector<Pane>& panes, const int cols[2], select::Target* t) {
    int row;
    if (p.lay_id == layout::kLayPcTopRow && name_hash(p.name) == layout::kNamePcTopRow) row = 0;
    else if (p.lay_id == layout::kLayPcBottomRow && name_hash(p.name) == layout::kNamePcBottomRow) row = 1;
    else return false;
    const auto same = [&p](const Pane& q) { return q.lay_id == p.lay_id && std::strcmp(q.name, p.name) == 0; };
    const int col = static_cast<int>(std::count_if(panes.begin(), panes.end(), [&](const Pane& q) { return same(q) && q.cx() < p.cx() - 1.f; }));
    const int drawn = static_cast<int>(std::count_if(panes.begin(), panes.end(), same));
    if (drawn != cols[row]) {   // the place from the left is the column only when every button of the row is drawn
        static int logged = -2;
        if (logged != drawn * 16 + cols[row]) NXLOG_I(kTag, "touch map: PC row %d draws %d buttons, its selector counts %d: no entry", row, drawn, cols[row]);
        logged = drawn * 16 + cols[row];
        return false;
    }
    *t = {select::Family::Selector, Kind::PcTop, 1 + row, col};
    return true;
}

// The cells of the child lists (select::shown_list) that stay in place while the content scrolls through them: cell n is pane `prefix`n
// of the list's layout (the Pokedex's: a cursor-flagged pane ending in a number). -1 when p is no cell of list l.
int cell_of(const Pane& p, select::List l) {
    switch (l) {
        case select::List::Dex: return p.lay_id == layout::kLayDexList && p.cursor ? trailing_number(p.name) : -1;
        case select::List::Habitat: return p.lay_id == layout::kLayHabitatList ? part_number(p.name, layout::kStemHabitatCard) : -1;
        case select::List::Tips: return p.lay_id == layout::kLayTipsList ? part_number(p.name, layout::kStemTip) : -1;
        default: return -1;
    }
}

// Cell n shows the list's entry list_first + n (its first row shown times the columns).
bool list_cell(const Pane& p, const Screen& sc, select::Target* t) {
    int n = sc.list_first < 0 ? -1 : cell_of(p, sc.list_kind);
    if (n < 0) return false;
    n += sc.list_first;
    if (n >= sc.list_count) return false;
    *t = {select::Family::Selector, sc.kind, 0, n};
    return true;
}

// A list whose entries are instances placed by the list (no number: the Settings rows, the challenge cards): the entry pane at
// (left + col_pitch * column, top + pitch * row) of the view at rest is entry (first row in view + row) * columns + column; the row
// under the bottom edge (Settings' under its description strip, the cards' under the prompts) counts. Mid-scroll (off the places): none.
bool grid_place(const Pane& p, const Screen& sc, float left, float top, float col_pitch, float pitch, select::Target* t) {
    if (sc.list_top < 0) return false;
    const float r = (p.y0 - top) / pitch, c = (p.x0 - left) / col_pitch;
    const int row = static_cast<int>(std::lround(r)), col = static_cast<int>(std::lround(c));
    if (std::fabs(r - row) > 0.15f || std::fabs(c - col) > 0.15f || row < 0 || row > sc.list_rows || col < 0 || col >= sc.list_cols) return false;
    const int n = (sc.list_top + row) * sc.list_cols + col;
    if (n >= sc.list_count) return false;
    *t = {select::Family::Selector, sc.kind, 0, n};
    return true;
}

// The family's index of entry pane p on screen sc, false when p is no entry of it. A parts pane carries the layout id of the screen
// layout it sits in (Pane::lay_id); the PC's buttons are the part layouts' own panes.
// A choice part's number (the choice layout's parts 0..5), -1 for any other pane.
int choice_part(const Pane& p) {
    return p.lay_id == layout::kLayChoices ? part_number(p.name, layout::kStemChoicePart) : -1;
}

// The choice index a choice part stands for in a box of `count` rows, -1 when the box does not show it (layout::kChoiceParts): parts
// 0..4 are the bottom five rows, part 5 the top row of a 6-row box.
int choice_index(int part, int count) {
    constexpr int kBottom = layout::kChoiceParts - 1;
    if (part < 0 || part >= layout::kChoiceParts || count <= 0 || count > layout::kChoiceParts) return -1;
    const int n = part == kBottom ? (count == layout::kChoiceParts ? 0 : -1) : part - (kBottom - count);
    return n >= 0 && n < count ? n : -1;
}

bool entry_of(const Pane& p, const std::vector<Pane>& panes, const Screen& sc, select::Target* t) {
    using select::Family;
    t->selector = 0;
    int n;
    switch (sc.kind) {
        case Kind::None:
            if (p.lay_id != layout::kLayHandyRow || (n = part_number(p.name, layout::kStemItemSlot)) < 0 || n >= layout::kHandySlots) return false;
            *t = {Family::HudPouch, sc.kind, 0, n};
            return true;
        case Kind::Bag:   // each range checked on its own: a bag with no handy bag (an early save) has none for the row
            // An open storage box: its slot NN is selector 0's index NN, before the bag grid's range (a probe run: count 60, bag slot 0 = 20).
            // Only a standard box (grid first kBoxPageSlots): a big box's pages are not proven, its slots are no entry.
            // A big box shows one of its three pages: its slot parts are named by page, 20 * page + k (the second page's 0020..0039,
            // a phone probe), and selector 0 holds the shown page's 20 slots (count 60, grid first 20 on every page). At rest
            // only the shown page's parts are in the picture; while a page slides both are, moving: none.
            if (p.lay_id == layout::kLayBoxGrid && (n = part_number(p.name, layout::kStemItemSlot)) >= 0) {
                if (sc.grid_first != layout::kBoxPageSlots || (n >= layout::kBoxPageSlots && sc.bag_state == layout::kBagPageSlide)) return false;
                n %= layout::kBoxPageSlots;
                *t = {Family::Selector, sc.kind, 0, n};
                return true;
            }
            if (p.lay_id == layout::kLayBagGrid && (n = part_number(p.name, layout::kStemItemSlot)) >= 0) {
                // While the page slides both pages' slots are drawn, moving: only the page selector's. At rest the picture holds the
                // shown page's slots only (a phone probe: 0000.. on page 1, 0030.. on page 2, under the page's own base pane),
                // so a slot at rest is the shown page's whatever the page selector reads.
                if (sc.grid_first < 0) return false;
                if (n / layout::kBagPageSlots != sc.page) {
                    if (sc.bag_state == layout::kBagPageSlide) return false;
                    if (g.page_logged != sc.page) NXLOG_I(kTag, "touch map: bag slot %d at rest while the page selector reads %d: the slot's page taken", n, sc.page);
                    g.page_logged = sc.page;
                }
                n = sc.grid_first + n % layout::kBagPageSlots;
                if (n > sc.grid_last) return false;   // past the shown page's last slot (a smaller bag, a short last page)
                *t = {Family::Selector, sc.kind, 0, n};
                return true;
            }
            if (p.lay_id != layout::kLayHandyRow || (n = part_number(p.name, layout::kStemItemSlot)) < 0 || n >= layout::kHandySlots || sc.handy_first < 0) return false;
            n += sc.handy_first;
            if (n > sc.handy_last) return false;
            *t = {Family::Selector, sc.kind, 0, n};
            return true;
        case Kind::MainMenu:
            if (p.lay_id != layout::kLayMainMenu || (n = part_number(p.name, layout::kStemMainMenuNode)) < 0) return false;
            *t = {Family::MainMenu, sc.kind, 0, n};
            return true;
        case Kind::Talk:
            if ((n = choice_index(choice_part(p), sc.choices)) < 0) return false;
            *t = {Family::Choice, sc.kind, 0, n};
            return true;
        case Kind::Requests:
            if (p.lay_id != layout::kLayRequests || (n = part_number(p.name, layout::kStemRequestCard)) < 0) return false;
            *t = {Family::Selector, sc.kind, 0, n};
            return true;
        case Kind::Dex:   // a header tab: selector 1 (the screen's tabs); a list cell: no other cursor-flagged pane of its layout ends in a number
            if (p.lay_id == layout::kLayHeader && stem_hash(p.name) == layout::kHeaderTabStem && (n = trailing_number(p.name)) >= 0) {
                if (n >= sc.tabs) return false;
                *t = {Family::Selector, sc.kind, 1, n};
                return true;
            }
            if (sc.list_kind == select::List::HabitatDetails) {   // a habitat's Pokemon: a round button by its column and row
                if (p.lay_id != layout::kLayRoundButton || !head_is(p.name, layout::kHeadRoundButton) || sc.list_top < 0) return false;
                const int col = p.cx() < menu_picture::kCanvasW * 0.5f ? 0 : 1;
                const float r = (p.y0 - layout::kRoundTop) / layout::kRoundPitch;
                const int row = static_cast<int>(std::lround(r));
                if (std::fabs(r - row) > 0.15f || row < 0 || row > 2 || (n = row * 2 + col) >= sc.list_count) return false;
                *t = {Family::Selector, sc.kind, 0, n};
                return true;
            }
            if (sc.list_kind == select::List::DexPage) {   // an entry page's tab k: selector 2 (changed by L / R, ui/pkp_menu_touch.cpp)
                if (p.lay_id != layout::kLayDexPageTabs || (n = part_number(p.name, layout::kStemDexPageTab)) < 0 || n >= sc.list_count) return false;
                *t = {Family::Selector, sc.kind, 2, n};
                return true;
            }
            return list_cell(p, sc, t);
        case Kind::Tips:
            return list_cell(p, sc, t);
        case Kind::Challenges:   // a card by its place, as a Settings row
            if (sc.list_kind != select::List::Challenges || p.lay_id != layout::kLayChallengeCard ||
                !head_is(p.name, layout::kHeadChallengeCard))
                return false;
            return grid_place(p, sc, layout::kChallengeLeft, layout::kChallengeTop, layout::kChallengeColPitch, layout::kChallengePitch, t);
        case Kind::PcItems:   // a row by its place
            if (sc.list_kind != select::List::PcItems || p.lay_id != layout::kLayPcItemsRow || name_hash(p.name) != layout::kNameButton) return false;
            return grid_place(p, sc, p.x0, layout::kPcItemsTop, 1.f, layout::kPcItemsPitch, t);   // one column: its own x
        case Kind::Shop:   // a card by its place, as a challenge card
            if (sc.list_kind != select::List::Shop || p.lay_id != layout::kLayShopCard || name_hash(p.name) != layout::kNameShopCard) return false;
            return grid_place(p, sc, layout::kShopLeft, layout::kShopTop, layout::kShopColPitch, layout::kShopPitch, t);
        case Kind::Settings:   // a row by its place
            if (sc.list_kind != select::List::Settings || p.lay_id != layout::kLaySettingsRow || name_hash(p.name) != layout::kNameSettingsRow) return false;
            return grid_place(p, sc, p.x0, layout::kSettingsTop, 1.f, layout::kSettingsPitch, t);
        case Kind::Dlc:
            if (p.lay_id != layout::kLayDlc) return false;
            if ((n = part_number(p.name, layout::kStemDlcTile)) >= 0) { *t = {Family::Selector, sc.kind, 0, n}; return true; }
            if ((n = part_number(p.name, layout::kStemDlcButton)) >= 0) { *t = {Family::Selector, sc.kind, 1, n + 1}; return true; }
            return false;
        case Kind::PcTop:
            return pc_entry(p, panes, sc.pc_cols, t);
        default:
            return false;
    }
}

// The entry under the point on a screen with no adapter: the smallest entry pane ([item]) holding it that belongs to a list (at least
// one other entry of its layout id with the same name stem), not a key guide part and not a full-screen backdrop. 0 when none.
const Pane* list_entry_at(const std::vector<Pane>& panes, float px, float py) {
    constexpr float kBackdrop = 0.5f * menu_picture::kCanvasW * menu_picture::kCanvasH;
    const Pane* best = nullptr;
    for (const Pane& p : panes) {
        if (!p.item || !p.contains(px, py) || p.area() >= kBackdrop || name_hash(p.name) == layout::kNameKeyGuidePill0) continue;
        if (best && p.area() >= best->area()) continue;
        if (std::none_of(panes.begin(), panes.end(), [&p](const Pane& q) { return &q != &p && q.item && menu_picture::same_list(p, q); })) continue;
        best = &p;
    }
    return best;
}

// The choice box's window (layout::kHeadChoiceWindow + its count): the choice parts are as wide as the longest text a box may hold (1289..1885 for a
// Yes / No window drawn at 1258..1556), so they count only inside it, and it is the box's only panel (a tap beside it is outside).
const Pane* choice_window(const std::vector<Pane>& panes) {
    for (const Pane& p : panes)
        if (p.lay_id == layout::kLayChoices && head_is(p.name, layout::kHeadChoiceWindow)) return &p;
    return nullptr;
}

// Where an entry pane takes a finger, so that a gap between two entries hits nothing (measured on 1280 x 720 frames). Item slots: the part
// is 128 px at a 106 px pitch, its round button about 88 px: the inner 70 %. Requests cards: the part is 560 x 268 at 550 / 256 px,
// the card drawn about 488 x 224: 6 % off each side. Choices: clipped to the window. Others: the pane.
Pane hit_rect(const Pane& p, const Pane* window) {
    Pane r = p;
    float inset = 0.f;   // of the width / height, each side
    if (p.lay_id == layout::kLayBagGrid || p.lay_id == layout::kLayHandyRow || p.lay_id == layout::kLayBoxGrid) inset = 0.15f;
    if (p.lay_id == layout::kLayRequests) inset = 0.06f;
    if (p.lay_id == layout::kLayDexPageTabs) {   // a 60 px tab icon: half the 92 px pitch's gap on each side, a bit above and below
        r.x0 -= 16.f; r.x1 += 16.f; r.y0 -= 12.f; r.y1 += 12.f;
        return r;
    }
    if (inset > 0.f) {
        const float dx = (p.x1 - p.x0) * inset, dy = (p.y1 - p.y0) * inset;
        r.x0 += dx; r.x1 -= dx; r.y0 += dy; r.y1 -= dy;
    } else if (p.lay_id == layout::kLayChoices && window) {
        r.x0 = std::max(r.x0, window->x0); r.x1 = std::min(r.x1, window->x1);
        r.y0 = std::max(r.y0, window->y0); r.y1 = std::min(r.y1, window->y1);
    }
    return r;
}

// The drawn shape of an entry (Where x0..y1, the press highlight's rectangle) where it is smaller than the hit rectangle: the main
// menu's icons and the Pokedex's cells are discs about 74 % / 78 % of their 180 px parts (a phone shot: 134 and 140 px),
// so 14 % off each side; a Requests card is drawn 488 x 224 in its 560 x 268 part. Item slots keep their hit rectangle (the inner
// 70 %, inside the drawn slot).
void set_entry_shape(Where* w, const Pane& p) {
    float ix = 0.f, iy = 0.f;   // of the width / height, each side
    if (p.lay_id == layout::kLayMainMenu || p.lay_id == layout::kLayDexList) ix = iy = 0.14f;
    else if (p.lay_id == layout::kLayRequests) { ix = 0.065f; iy = 0.085f; }
    else if (p.lay_id == layout::kLayHabitatList) {   // the card, a rounded blob 344 x 220 in its 344 x 240 cell: a pill well inside it
        ix = 0.08f; iy = 0.14f;
        w->radius = 1e6f;
    } else if (p.lay_id == layout::kLayChallengeCard) {   // the card drawn about 12 px inside its 608 x 344 pane (a phone shot)
        w->x0 = p.x0 + 14.f; w->x1 = p.x1 - 14.f; w->y0 = p.y0 + 12.f; w->y1 = p.y1 - 12.f;
        w->radius = 30.f;
        return;
    } else if (p.lay_id == layout::kLayTipsList) {   // the cell's button at 137..792 in its 87..819 cell, 5 px in at the top
        w->x0 = p.x0 + 56.f; w->x1 = p.x1 - 33.f; w->y0 = p.y0 + 9.f; w->y1 = p.y1 - 9.f;
        w->radius = 28.f;
        return;
    } else if (p.lay_id == layout::kLaySettingsRow) {   // its frame (kNameSettingsRow) is the drawn row, its corners rounded about 45 px
        w->x0 = p.x0 + 10.f; w->x1 = p.x1 - 10.f; w->y0 = p.y0 + 10.f; w->y1 = p.y1 - 10.f;
        w->radius = 40.f;
        return;
    } else if (p.lay_id == layout::kLayDexPageTabs) {   // the tab's own 60 px hit area round its 52 px icon
        w->x0 = p.x0 + 4.f; w->x1 = p.x1 - 4.f; w->y0 = p.y0 + 4.f; w->y1 = p.y1 - 4.f;
        return;
    } else return;
    const float dx = (p.x1 - p.x0) * ix, dy = (p.y1 - p.y0) * iy;
    w->x0 = p.x0 + dx; w->x1 = p.x1 - dx; w->y0 = p.y0 + dy; w->y1 = p.y1 - dy;
}

// A Settings row's value strip under the point (layout::kLaySettingsValues, one instance inside the row): the d-pad steps from the
// current value (layout::kNameValueCursor) to the touched one, values in their order left to right. 0 when the point is on no strip (the label),
// on the current value, or the strip has no cursor drawn.
int settings_steps(const std::vector<Pane>& panes, const Pane& row, float px, bool* on_values) {
    const Pane* strip = nullptr;
    for (const Pane& q : panes)
        if (q.lay_id == layout::kLaySettingsValues && name_hash(q.name) == layout::kNameFrame && q.cy() > row.y0 && q.cy() < row.y1 &&
            px >= q.x0 - 20.f && px <= q.x1 + 20.f)
            strip = &q;
    if (!strip) return 0;
    std::vector<float> xs;
    float cursor = -1e9f;
    for (const Pane& q : panes) {
        if (q.lay != strip->lay) continue;
        if (part_number(q.name, layout::kStemSettingsValue) >= 0) xs.push_back(q.cx());
        else if (name_hash(q.name) == layout::kNameValueCursor) cursor = q.cx();
    }
    if (xs.size() < 2 || cursor < -1e8f) return 0;
    *on_values = true;
    std::sort(xs.begin(), xs.end());
    const auto nearest = [&xs](float x) {
        size_t k = 0;
        for (size_t i = 1; i < xs.size(); ++i)
            if (std::fabs(xs[i] - x) < std::fabs(xs[k] - x)) k = i;
        return static_cast<int>(k);
    };
    return nearest(px) - nearest(cursor);
}

// A Settings slider row: the bar (layout::kNameGaugeBar) and its knob (kNameGaugeKnob)
// (probe run, a slider row: bar 827..1587, knob 20 px wide at 1197..1217 for 3 of 1..5).
Bar bar_of(const std::vector<Pane>& panes, int lay) {
    Bar b;
    bool bar = false;
    for (const Pane& q : panes) {
        if (q.lay != lay || q.lay < 0) continue;
        if (name_hash(q.name) == layout::kNameGaugeBar) { b.x0 = q.x0; b.x1 = q.x1; bar = true; }
        else if (name_hash(q.name) == layout::kNameGaugeKnob) b.knob = q.cx();
    }
    if (!bar || b.x1 - b.x0 < 10.f || b.knob < -0.5f) return {};
    b.knob = std::clamp((b.knob - b.x0) / (b.x1 - b.x0), 0.f, 1.f);
    return b;
}
int lay_index(uint64_t layout_ptr) {
    const auto& ls = menu_picture::picture().layouts;
    for (size_t i = 0; i < ls.size(); ++i)
        if (layout_ptr && ls[i].ptr == layout_ptr) return static_cast<int>(i);
    return -1;
}

// A panel the PC draws inside its own screen is open (the environment details, the checkbox popup): its panes cover the PC's buttons,
// which stay in the picture under it, so a tap there is no button. The PC's popup 0x100 is not among them: its layout is not known
// (core/pkp_layout.h).
bool pc_panel(const std::vector<Pane>& panes) {
    return std::any_of(panes.begin(), panes.end(), [](const Pane& p) {
        return p.lay_id == layout::kLayComfortLine || p.lay_id == layout::kLayPcCheckbox;
    });
}

}  // namespace detail

using namespace detail;

Scroll list_at(float u, float v, float aspect) {
    Screen sc;
    {
        std::lock_guard<std::mutex> lock(g.m);
        sc = g.screen;
    }
    Scroll s;
    const int age = menu_picture::age_ms();
    if (age < 0 || age > kPictureMaxMs) return s;
    float px, py;
    menu_picture::to_canvas(u, v, aspect, &px, &py);
    const std::vector<Pane>& panes = menu_picture::picture().panes;
    s.screen = sc.kind;
    // the PC's environment details: its comfort lines, a line per d-pad step
    if (sc.kind == Kind::PcTop) {
        for (const Pane& p : panes)
            if (p.lay_id == layout::kLayComfortLine && name_hash(p.name) == layout::kNameFrame && py >= p.y0 - 200.f && py <= p.y1 + 200.f &&
                px >= p.x0 && px <= p.x1) {
                s.ok = s.pulses = true;
                s.pitch = layout::kComfortPitch;
                return s;
            }
        return s;
    }
    if (!sc.list || sc.list_kind == select::List::DexPage || sc.list_count <= 0) return s;
    s.cols = sc.list_cols;
    s.rows = sc.list_rows;
    s.count = sc.list_count;
    // the list's area and pitch from its cells: the cell numbered 0 and the one a row below (numbered cols)
    if (sc.list_kind == select::List::Settings || sc.list_kind == select::List::Challenges || sc.list_kind == select::List::Shop ||
        sc.list_kind == select::List::PcItems) {   // rows by place
        float x0 = layout::kSettingsLeft, x1 = layout::kSettingsRight, top = layout::kSettingsTop, pitch = layout::kSettingsPitch;
        if (sc.list_kind == select::List::Challenges) {
            x0 = layout::kChallengeLeft; x1 = x0 + 3.f * layout::kChallengeColPitch; top = layout::kChallengeTop; pitch = layout::kChallengePitch;
        } else if (sc.list_kind == select::List::Shop) {
            x0 = layout::kShopLeft; x1 = x0 + 5.f * layout::kShopColPitch; top = layout::kShopTop; pitch = layout::kShopPitch;
        } else if (sc.list_kind == select::List::PcItems) {   // one column of rows, as Settings'
            x0 = layout::kPcItemsLeft; x1 = x0 + layout::kPcItemsWidth; top = layout::kPcItemsTop; pitch = layout::kPcItemsPitch;
        }
        if (px < x0 || px > x1 || py < top || py > top + pitch * (sc.list_rows + 1)) return s;
        s.ok = true;
        s.pitch = pitch;
        return s;
    }
    // the cells of the rows in view: the first one shows the list's first row in view (cell 0 is `shift` rows above it, off the view)
    if (sc.list_first < 0 || sc.list_top < 0) return s;
    const int k0 = sc.list_top * sc.list_cols - sc.list_first;
    float x0 = 1e9f, y0 = 0.f, x1 = -1e9f, c0 = -1.f, c1 = -1.f;
    for (const Pane& p : panes) {
        const int n = cell_of(p, sc.list_kind);
        if (n < 0) continue;
        if (n == k0) { c0 = p.cy(); y0 = p.y0; }
        if (n == k0 + sc.list_cols) c1 = p.cy();
        x0 = std::min(x0, p.x0); x1 = std::max(x1, p.x1);
    }
    if (c0 < 0.f || c1 <= c0 || px < x0 || px > x1 || py < y0 || py > y0 + (c1 - c0) * std::max(1, sc.list_rows)) return s;
    s.ok = true;
    s.pitch = c1 - c0;
    return s;
}

float knob_of(uint64_t row_layout) {
    const int age = menu_picture::age_ms();
    const int lay = age >= 0 && age <= kPictureMaxMs ? lay_index(row_layout) : -1;
    return lay < 0 ? -1.f : bar_of(menu_picture::picture().panes, lay).knob;
}

float bar_at(uint64_t row_layout, float u, float v, float aspect) {
    const int age = menu_picture::age_ms();
    const int lay = age >= 0 && age <= kPictureMaxMs ? lay_index(row_layout) : -1;
    const Bar b = lay < 0 ? Bar{} : bar_of(menu_picture::picture().panes, lay);
    if (b.knob < 0.f) return -1.f;
    float px, py;
    menu_picture::to_canvas(u, v, aspect, &px, &py);
    return std::clamp((px - b.x0) / (b.x1 - b.x0), 0.f, 1.f);
}

}  // namespace nxrt::games::pkp::touch_map
