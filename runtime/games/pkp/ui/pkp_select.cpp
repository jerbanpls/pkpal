// SPDX-License-Identifier: GPL-3.0-or-later
// Game layer: direct selection (pkp_select.h). The recipes, per family:
// - Selector (the bag): what the selector's own input step (main+0xe98da8) does after a d-pad move, with the index given: kSelSet,
//   then, if the index changed, the changed callback (it redraws cursor, highlight and bubble; the index write alone moves nothing on
//   screen), then the move sound when the callback returns true. Bag states allowed: browsing, an item carried, the page slide (all
//   three proven); a dialog and every other state are refused. An open storage box is the same screen and selector (box slots first,
//   then the bag's). Only selector 0 (the cursor) is proven.
// - Selector on Requests and DLC: the same recipe while the selectors take input; a DLC tile sets the column selector to the tile row
//   first (run_cards).
// - Choice: the same recipe on selector 0 of the talk window's choice widget (kTalkChoices), while the widget is shown (1 or 2).
// - Selector on the Pokedex, Tips and Settings: the same recipe on the shown child list's cursor (the list child's selector 0: the
//   Pokedex list, the Habitat Dex grid, the Tips topics, the Settings rows) or on the Pokedex's category tabs.
// - Selector on the PC: the same recipe on its row selector, then the row's column selector (run_pc).
// - MainMenu: its selector is not what it draws; the selection is the screen's node pair. Write it as the d-pad handlers
//   (main+0xfc8350 ..) do, then kMenuMoved(screen, 0); only while it takes input (kMenuInput == 1), which the handlers check too.
// - HudPouch: no screen open (the world HUD is not on the stack): kSetSlot(player, 0x78 + n), then kItemBarRefresh(0, 1, 1) (the
//   setter alone does not move the HUD cursor). Read back from the selected slot in the save data.
// Player 1 only (stack 0, sound and HUD refresh for player index 0); the second player is not proven.
#include "ui/pkp_select.h"
#include "core/pkp_guest.h"
#include "core/pkp_layout.h"

#include <algorithm>
#include <iterator>
#include <mutex>

#include "nxrt/log.h"

namespace nxrt::games::pkp::select {
namespace {

using guest::ok;
using guest::rd;
using guest::wr;
using screens::Kind;

constexpr const char* kTag = "touch";
constexpr uint16_t kMaxSound = 0x27cd;  // a select plays its cursor sound only for an id in 1..0x1c15; 0 / 0xffff: none

// The hand-over between the main thread and the tick. The tick holds the lock while it runs a request (a few guest calls), so a
// poll never sees a taken request as neither pending nor finished.
struct Hand {
    std::mutex m;
    uint32_t issued = 0;    // the last ticket handed out
    uint32_t pending = 0;   // the ticket waiting for the tick, 0 none
    Target target{};
    uint64_t asked = 0;     // ticks when the pending ticket was asked (the log: how many ticks it waited)
    uint64_t ticks = 0;     // game-frame ticks seen
    // The last tickets the tick ran and how each ended, so a caller that polls late (after a later request has run) still reads its own.
    struct Ran { uint32_t ticket = 0; Result result = Result::Pending; };
    Ran ran[8];
    size_t next = 0;
};
Hand h;

// Checks shared by the selector families, then the generic recipe. nullptr: the index reads back as asked.
const char* set_selector(::Ctx* c, uint64_t base, uint64_t sel, int index) {
    if (!sel || !ok(sel, layout::kSelNoInput + 1)) return "widget";
    if (index < 0 || index >= screens::count(sel)) return "index";
    if (rd<uint8_t>(sel + layout::kSelNoInput)) return "state";
    const int before = screens::selected(sel);
    if (before != index) {
        const uint64_t sp = guest::scratch(c);
        guest::call(c, base + layout::kSelSet, sel, static_cast<uint64_t>(index), 0, 0, 0, sp);
        const uint64_t cb = rd<uint64_t>(sel + layout::kSelCallback);
        if (screens::selected(sel) != before && cb) {
            const uint64_t r = guest::call(c, cb, rd<uint64_t>(sel + layout::kSelOwner), rd<uint64_t>(sel + layout::kSelArg), 0, 0, 0, sp);
            const uint16_t sound = rd<uint16_t>(sel + layout::kSelSound);
            if ((r & 1) && sound >= 1 && sound <= kMaxSound) guest::call(c, base + layout::kPlaySound, 0, sound, 0, 0, 0, sp);
        }
    }
    return screens::selected(sel) == index ? nullptr : "readback";
}

const char* run_bag(::Ctx* c, uint64_t base, const screens::Top& top, const Target& t) {
    if (t.selector != 0) return "selector";
    if (!ok(top.screen, layout::kBagContainer + 1)) return "widget";
    const int32_t s = rd<int32_t>(top.screen + layout::kBagState);
    if (s != layout::kBagBrowsing && s != layout::kBagCarrying && s != layout::kBagPageSlide) return "state";
    return set_selector(c, base, screens::selector(top.screen, 0), t.index);
}

// Requests (selector 0 the cards) and DLC (selector 0 the tiles of the tile row, selector 1 the column: the tile row or one of two buttons).
// Their state check is the selectors' own no-input flag (kSelNoInput, in set_selector): set while the screen opens and closes, clear
// while it is idle (the screens' +0xa4 is a state number of each screen's own, not a "takes input" flag there: DLC idle reads 3).
// A DLC tile moves nothing unless selector 1 is on the tile row, so a tile sets selector 1 to 0 first.
const char* run_cards(::Ctx* c, uint64_t base, const screens::Top& top, const Target& t) {
    if (t.screen == Kind::Requests) return t.selector == 0 ? set_selector(c, base, screens::selector(top.screen, 0), t.index) : "selector";
    if (t.selector == 1) return set_selector(c, base, screens::selector(top.screen, 1), t.index);
    if (t.selector != 0) return "selector";
    if (const char* why = set_selector(c, base, screens::selector(top.screen, 1), 0)) return why;
    return set_selector(c, base, screens::selector(top.screen, 0), t.index);
}

// The Pokedex, Tips, Settings: selector 0 the shown child list's cursor (shown_list), selector 1 the Pokedex's category tabs (its
// selector 0), only while the Pokedex list is shown (a tab change under an entry's page or the Habitat Dex: no). Never the Settings
// screen's own selector 0 (its tabs): a tab change goes through the options module's hook (ui/pkp_options.cpp change_tab).
const char* run_list(::Ctx* c, uint64_t base, const screens::Top& top, const Target& t) {
    List which = List::None;
    const uint64_t list = shown_list(c, base, top, &which);
    if (!list || which == List::DexPage) return "widget";   // the page's tabs change by L / R (ui/pkp_menu_touch.cpp)
    if (t.selector == 1) return t.screen == Kind::Dex && which == List::Dex ? set_selector(c, base, screens::selector(top.screen, 0), t.index) : "selector";
    if (t.selector != 0) return "selector";
    const uint64_t sel = screens::selector(list, 0);
    if (t.first_row > 0 && ok(sel, layout::kSelFirstRow + 4)) {   // the last row of that view first: the list scrolls just far enough to show it
        const int last = (t.first_row + rd<int32_t>(sel + layout::kSelRows)) * std::max(1, screens::columns(sel)) - 1;
        if (const char* why = set_selector(c, base, sel, std::min(last, screens::count(sel) - 1))) return why;
    }
    return set_selector(c, base, sel, t.index);
}

// The PC: selector 0 the row (0 top, 1 bottom), selector 1 + row that row's column. Two requests, one per tick
// (ui/pkp_menu_touch.cpp queues them): the row (its callback draws the cursor in the row), then the column, which is refused unless
// the row is already that one (the screen's own update may run between them, as between two pad moves).
const char* run_pc(::Ctx* c, uint64_t base, const screens::Top& top, const Target& t) {
    if (t.selector == 0) return set_selector(c, base, screens::selector(top.screen, 0), t.index);
    if (t.selector != 1 && t.selector != 2) return "selector";
    if (screens::selected(screens::selector(top.screen, 0)) != t.selector - 1) return "row";
    return set_selector(c, base, screens::selector(top.screen, t.selector), t.index);
}

const char* run_choice(::Ctx* c, uint64_t base, const screens::Top& top, const Target& t) {
    if (t.selector != 0) return "selector";
    const uint64_t w = guest::call(c, base + layout::kTalkChoices, top.screen, 0, 0, 0, 0, guest::scratch(c));
    if (!ok(w, layout::kWidgetShown + 4)) return "widget";
    const int32_t shown = rd<int32_t>(w + layout::kWidgetShown);
    if (shown != layout::kWidgetShowing && shown != layout::kWidgetStateShown) return "state";
    return set_selector(c, base, screens::selector(w, 0), t.index);
}

const char* run_menu(::Ctx* c, uint64_t base, const screens::Top& top, const Target& t) {
    const uint64_t s = top.screen;
    if (!ok(s, layout::kMenuPrevious + 8)) return "widget";
    if (t.index < 0 || static_cast<uint64_t>(t.index) >= rd<uint64_t>(s + layout::kMenuNodeCount)) return "index";
    if (rd<int32_t>(s + layout::kMenuInput) != 1) return "state";
    const uint64_t node = rd<uint64_t>(s + layout::kMenuNodes) + layout::kMenuNodeSize * static_cast<uint64_t>(t.index);
    if (!ok(node, layout::kMenuNodeSize)) return "widget";
    const uint64_t cur = rd<uint64_t>(s + layout::kMenuCurrent);
    if (node != cur) {
        wr<uint64_t>(s + layout::kMenuPrevious, cur);
        wr<uint64_t>(s + layout::kMenuCurrent, node);
        guest::call(c, base + layout::kMenuMoved, s, 0, 0, 0, 0, guest::scratch(c));
    }
    return rd<uint64_t>(s + layout::kMenuCurrent) == node ? nullptr : "readback";
}

const char* run_pouch(::Ctx* c, uint64_t base, const Target& t) {
    if (t.index < 0 || t.index >= layout::kHandySlots) return "index";
    const uint64_t mgr = guest::deref(base + layout::kPlayerManager);
    const uint64_t player = mgr ? guest::deref(mgr + layout::kManagerPlayer) : 0;
    const uint64_t save = guest::deref(base + layout::kSaveRoot);
    const uint64_t at = save + layout::kSelectedSlot;
    if (!player || !save || !ok(at, 2)) return "widget";
    const uint32_t slot = layout::kHandySlot0 + static_cast<uint32_t>(t.index);
    const uint64_t sp = guest::scratch(c);
    guest::call(c, base + layout::kSetSlot, player, slot, 0, 0, 0, sp);
    guest::call(c, base + layout::kItemBarRefresh, 0, 1, 1, 0, 0, sp);
    return rd<uint16_t>(at) == slot ? nullptr : "readback";
}

const char* run(::Ctx* c, uint64_t base, const Target& t) {
    const screens::Top top = screens::top(base, 0);
    if (top.kind != t.screen) return "screen";
    switch (t.family) {
        case Family::Choice: return t.screen == Kind::Talk ? run_choice(c, base, top, t) : "screen";
        case Family::MainMenu: return t.screen == Kind::MainMenu ? run_menu(c, base, top, t) : "screen";
        case Family::HudPouch: return t.screen == Kind::None ? run_pouch(c, base, t) : "screen";
        case Family::Selector: break;
    }
    if (t.screen == Kind::Bag) return run_bag(c, base, top, t);
    if (t.screen == Kind::Requests || t.screen == Kind::Dlc) return run_cards(c, base, top, t);
    if (t.screen == Kind::Dex || t.screen == Kind::Tips || t.screen == Kind::Settings || t.screen == Kind::Challenges ||
        t.screen == Kind::Shop || t.screen == Kind::PcItems)
        return run_list(c, base, top, t);
    if (t.screen == Kind::PcTop) return run_pc(c, base, top, t);
    return "state";   // the rest: no state check proven
}

}  // namespace

const char* family_name(Family f) {
    switch (f) {
        case Family::Selector: return "selector";
        case Family::HudPouch: return "hud_pouch";
        case Family::MainMenu: return "main_menu";
        case Family::Choice: return "choice";
    }
    return "?";
}

uint32_t request(const Target& t) {
    std::lock_guard<std::mutex> lock(h.m);
    if (++h.issued == 0) ++h.issued;
    h.pending = h.issued;
    h.target = t;
    h.asked = h.ticks;
    return h.issued;
}

Result poll(uint32_t ticket) {
    std::lock_guard<std::mutex> lock(h.m);
    if (ticket && ticket == h.pending) return Result::Pending;
    for (const Hand::Ran& r : h.ran)
        if (ticket && r.ticket == ticket) return r.result;
    return Result::Refused;   // replaced before the tick took it, or older than the last 8 run
}

void cancel(uint32_t ticket) {
    std::lock_guard<std::mutex> lock(h.m);
    if (ticket && ticket == h.pending) h.pending = 0;
}

void cancel_pending() {
    std::lock_guard<std::mutex> lock(h.m);
    h.pending = 0;
}

const char* list_name(List l) {
    switch (l) {
        case List::None: return "none";
        case List::Dex: return "dex";
        case List::Habitat: return "habitat";
        case List::DexPage: return "dex_page";
        case List::Tips: return "tips";
        case List::Settings: return "settings";
        case List::Challenges: return "challenges";
        case List::Shop: return "shop";
        case List::HabitatDetails: return "habitat_details";
        case List::PcItems: return "pc_items";
    }
    return "?";
}

uint64_t shown_list(::Ctx* c, uint64_t base, const screens::Top& top, List* which) {
    *which = List::None;
    struct Child { screens::Kind kind; uint32_t id; uint16_t cls; List list; };
    // the Pokedex screen shows one of its three at a time (the others read state 0)
    static constexpr Child kChildren[] = {
        {Kind::Dex, layout::kDexList, layout::kClassDexList, List::Dex},
        {Kind::Dex, layout::kDexPage, layout::kClassDexPage, List::DexPage},
        {Kind::Dex, layout::kHabitatList, layout::kClassHabitatList, List::Habitat},
        {Kind::Dex, layout::kHabitatDetails, layout::kClassHabitatDetails, List::HabitatDetails},
        {Kind::Tips, layout::kTipsList, layout::kClassTipsList, List::Tips},
        {Kind::Settings, layout::kSettingsList, layout::kClassSettingsList, List::Settings},
        {Kind::Challenges, layout::kChallengeCards, layout::kClassChallengeList, List::Challenges},
        {Kind::Shop, layout::kShopList, layout::kClassShopList, List::Shop},
        {Kind::PcItems, layout::kPcItemsList, layout::kClassPcItemsList, List::PcItems},
    };
    if (!ok(top.screen, layout::kUiSelectors + 8)) return 0;
    const uint64_t sp = guest::scratch(c);
    for (const Child& k : kChildren) {
        if (k.kind != top.kind) continue;
        wr<uint16_t>(sp + 0x10, 0);
        const uint64_t w = guest::call(c, base + layout::kChildOf, top.screen + layout::kUiChildren, k.id, sp + 0x10, 0, 0, sp);
        if (rd<uint16_t>(sp + 0x10) != k.cls || !ok(w, layout::kWidgetShown + 4)) continue;
        const int32_t shown = rd<int32_t>(w + layout::kWidgetShown);
        if (shown != layout::kWidgetShowing && shown != layout::kWidgetStateShown) continue;
        *which = k.list;
        return w;
    }
    return 0;
}

int hud_slot(uint64_t base) {
    const uint64_t save = guest::deref(base + layout::kSaveRoot);
    if (!save || !ok(save + layout::kSelectedSlot, 2)) return -1;
    const int n = rd<uint16_t>(save + layout::kSelectedSlot) - static_cast<int>(layout::kHandySlot0);
    return n >= 0 && n < layout::kHandySlots ? n : -1;
}

void tick(::Ctx* c, uint64_t base) {
    std::lock_guard<std::mutex> lock(h.m);
    const uint64_t done = ++h.ticks;
    if (!h.pending) return;
    const uint32_t ticket = h.pending;
    const Target t = h.target;
    h.pending = 0;
    const char* why = run(c, base, t);
    h.ran[h.next++ % std::size(h.ran)] = {ticket, why ? Result::Refused : Result::Done};
    if (why) NXLOG_I(kTag, "select: ticket %u refused (%s)", ticket, why);
    else NXLOG_D(kTag, "select: ticket %u family %s index %d asked %llu done %llu", ticket, family_name(t.family), t.index,
                 static_cast<unsigned long long>(h.asked), static_cast<unsigned long long>(done));
}

}  // namespace nxrt::games::pkp::select
