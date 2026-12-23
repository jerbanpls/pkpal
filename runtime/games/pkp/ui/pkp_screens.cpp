// SPDX-License-Identifier: GPL-3.0-or-later
// Game layer: the open-screen stack and selectors (pkp_screens.h). The stack is the one the bag's own frame (main+0xfeee78) compares
// its id with to know it is on top; the bag and the main menu are its only entry while open, a choice box or a sub-screen over the
// main menu makes two, and it is empty in the world. Kinds are told apart by the screen's UI class, not by its vtable.
#include "ui/pkp_screens.h"
#include "core/pkp_guest.h"
#include "core/pkp_layout.h"

namespace nxrt::games::pkp::screens {
namespace {

using guest::ok;
using guest::rd;

constexpr uint64_t kMaxScreens = 64;   // a count above this is a stack being torn down or not a stack

Kind kind_of(uint32_t cls) {
    switch (cls) {
        case layout::kClassBag: return Kind::Bag;
        case layout::kClassMainMenu: return Kind::MainMenu;
        case layout::kClassTalk: return Kind::Talk;
        case layout::kClassRequests: return Kind::Requests;
        case layout::kClassDlc: return Kind::Dlc;
        case layout::kClassTips: return Kind::Tips;
        case layout::kClassTitle: return Kind::Title;
        case layout::kClassDex: return Kind::Dex;
        case layout::kClassPcTop: return Kind::PcTop;
        case layout::kClassPhoto: return Kind::Photo;
        case layout::kClassSettings: return Kind::Settings;
        case layout::kClassChallenges: return Kind::Challenges;
        case layout::kClassShop: return Kind::Shop;
        case layout::kClassPcItems: return Kind::PcItems;
        default: return Kind::Other;
    }
}

}  // namespace

const char* kind_name(Kind k) {
    switch (k) {
        case Kind::None: return "none";
        case Kind::Bag: return "bag";
        case Kind::MainMenu: return "main_menu";
        case Kind::Talk: return "talk";
        case Kind::Requests: return "requests";
        case Kind::Dlc: return "dlc";
        case Kind::Tips: return "tips";
        case Kind::Title: return "title";
        case Kind::Dex: return "dex";
        case Kind::PcTop: return "pc_top";
        case Kind::Photo: return "photo";
        case Kind::Settings: return "settings";
        case Kind::Challenges: return "challenges";
        case Kind::Shop: return "shop";
        case Kind::PcItems: return "pc_items";
        case Kind::Other: return "other";
    }
    return "?";
}

Top top(uint64_t base, int player, int depth) {
    if (player < 0 || depth < 0) return {0, 0, Kind::None};
    const uint64_t owner = guest::deref(base + layout::kUiOwner);
    const uint64_t stack = owner ? guest::deref(owner + layout::kUiStacks + 8 * static_cast<uint64_t>(player)) : 0;
    if (!ok(stack, 16)) return {0, 0, Kind::None};
    const uint64_t data = rd<uint64_t>(stack), n = rd<uint64_t>(stack + 8);
    if (n <= static_cast<uint64_t>(depth) || n > kMaxScreens || !ok(data, 8 * n)) return {0, 0, Kind::None};
    const uint64_t screen = rd<uint64_t>(data + 8 * (n - 1 - static_cast<uint64_t>(depth)));
    if (!ok(screen, layout::kUiSelectors + 8)) return {0, 0, Kind::None};
    const uint64_t id = rd<uint64_t>(screen + layout::kUiId);
    // A screen still being built has no id record yet: Other with class 0 until it has one.
    const uint32_t cls = ok(id, 2) ? rd<uint16_t>(id) : 0;
    return {screen, cls, kind_of(cls)};
}

uint64_t selector(uint64_t widget, int n) {
    if (n < 0 || !ok(widget, layout::kUiSelectors + 8)) return 0;
    const uint64_t list = rd<uint64_t>(widget + layout::kUiSelectors);
    if (!ok(list, layout::kSelListCount + 8)) return 0;
    const uint64_t data = rd<uint64_t>(list + layout::kSelList), size = rd<uint64_t>(list + layout::kSelListCount);
    const uint64_t at = data + 8 * static_cast<uint64_t>(n);
    if (static_cast<uint64_t>(n) >= size || !ok(at, 8)) return 0;
    const uint64_t sel = rd<uint64_t>(at);
    return ok(sel, layout::kSelIndex + 4) ? sel : 0;
}

int selected(uint64_t sel) { return ok(sel, layout::kSelIndex + 4) ? rd<int32_t>(sel + layout::kSelIndex) : -1; }

int count(uint64_t sel) {
    const uint64_t model = ok(sel, layout::kSelModel + 8) ? rd<uint64_t>(sel + layout::kSelModel) : 0;
    return ok(model, layout::kSelModelCount + 4) ? rd<int32_t>(model + layout::kSelModelCount) : -1;
}

int columns(uint64_t sel) { return ok(sel, layout::kSelColumns + 4) ? rd<int32_t>(sel + layout::kSelColumns) : -1; }

bool input_off(uint64_t sel) { return ok(sel, layout::kSelNoInput + 1) && rd<uint8_t>(sel + layout::kSelNoInput) != 0; }

bool menu_up(uint64_t base) { return top(base, 0).kind != Kind::None; }

}  // namespace nxrt::games::pkp::screens
