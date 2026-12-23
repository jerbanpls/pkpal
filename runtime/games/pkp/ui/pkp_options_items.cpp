// SPDX-License-Identifier: GPL-3.0-or-later
// In-game Options, the item editor's rows (pkp_options_model.h, pkp_item_edit.h; [pkp] item_editor): part of the Inventory tab
// (pkp_options.cpp).
//  * "Item" picks one of the bag's stacks, read when the screen opens; "New count" is the count that stack gets when the screen commits
//    ("Keep" changes nothing).
//  * "Item list" picks a page of the game's items, "Item to add" an item of that page, "Add count" how many go into the bag, once,
//    when the screen commits ("None" adds nothing). Only the page takes effect at once: it changes the names the next row shows.
// A discard drops them like every other row. While the bag cannot be edited (the mod is off, Link Play, no save) one read-only row says
// why; an empty bag has that row in place of the first two, and items can still be added. The screen's hooks run on the game thread, so
// the bag is read and written with that thread's Ctx (kernel::this_ctx), as item_edit asks.
#include "ui/pkp_options_model.h"

#include <algorithm>
#include <cstdio>
#include <string>
#include <vector>

#include "nxrt/kernel.h"
#include "ui/pkp_item_edit.h"

namespace nxrt::games::pkp::options_detail {
namespace {

constexpr int kStackRows = 2, kAddRows = 3;
constexpr int kPage = 100;                     // items per position of the Item list row: a slider has at most 256 positions, the game
                                               // has thousands of items

item_edit::Bag g_bag;                          // the bag when the screen opened
std::string g_labels[256];                     // the Item row's text per stack (a slider has at most 256 positions)
std::vector<uint16_t> g_add_ids;               // the items that can be added, read once (item_edit::list_addable)
int g_page = 0;                                // the Item list row's page
std::string g_add_labels[kPage];               // the Item to add row's text per item of that page
Row g_item_rows[kStackRows + kAddRows];        // filled by load_items

// A name as the rows show it: without the game's markup tags (<...>), or the item's number when it has no name.
std::string shown_name(uint32_t id, const std::string& name) {
    std::string out;
    bool tag = false;
    for (const char ch : name) {
        if (ch == '<') tag = true;
        else if (ch == '>') tag = false;
        else if (!tag) out += ch;
    }
    return out.empty() ? "Item " + std::to_string(id) : out;
}
std::string stack_label(const item_edit::Stack& s) { return shown_name(s.id, s.name) + " x" + std::to_string(s.count); }

int stack_count() { return static_cast<int>(std::min<size_t>(g_bag.stacks.size(), std::size(g_labels))); }
int add_count() { return static_cast<int>(g_add_ids.size()); }
int pages() { return (add_count() + kPage - 1) / kPage; }
int page_items() { return std::clamp(add_count() - g_page * kPage, 0, kPage); }

const char* item_text(int v, char*, size_t) { return v >= 0 && v < stack_count() ? g_labels[v].c_str() : ""; }
int item_max() { return std::max(stack_count() - 1, 0); }
int count_max() { return static_cast<int>(g_bag.max_stack); }
const char* page_text(int v, char* out, size_t n) {   // the item numbers it holds
    if (v < 0 || v >= pages()) return "";
    std::snprintf(out, n, "Items %u to %u", g_add_ids[v * kPage], g_add_ids[std::min((v + 1) * kPage, add_count()) - 1]);
    return out;
}
int page_max() { return std::max(pages() - 1, 0); }
const char* add_text(int v, char*, size_t) { return v >= 0 && v < page_items() ? g_add_labels[v].c_str() : ""; }
int add_max() { return std::max(page_items() - 1, 0); }

constexpr const char* kUnavailable[4] = {"Unavailable", "Unavailable"};

// Shows page p of the items: the names are looked up here, not while the row is drawn.
void load_page(::Ctx* c, int p) {
    g_page = std::clamp(p, 0, page_max());
    for (int i = 0; i < page_items(); ++i) {
        const uint32_t id = g_add_ids[g_page * kPage + i];
        g_add_labels[i] = shown_name(id, item_edit::name_of(c, id)) + " (" + std::to_string(id) + ")";
    }
}

// The items that can be added: the ids are read at the first open that finds them, the first page's names at every open (the language).
bool load_addable(::Ctx* c) {
    if (g_add_ids.empty()) {
        g_add_ids.resize(item_edit::kAddIdMax);
        g_add_ids.resize(item_edit::list_addable(c, g_add_ids.data(), g_add_ids.size()));
    }
    load_page(c, 0);
    return !g_add_ids.empty();
}

struct Shown {
    int stacks = 1;   // the rows of the bag's stacks: kStackRows, or 1 (the "Unavailable" row)
    int add = 0;      // the rows that add an item, after them: kAddRows or 0
};

// Reads the bag again and fills the rows.
Shown load_items(::Ctx* c) {
    const bool on = item_edit::enabled();
    g_bag = c && on ? item_edit::read_bag(c) : item_edit::Bag{};
    if (!on) g_bag.why = "Switch on Item editor in the Gameplay tab and start the game again.";
    const auto none = [](const S&) { return 0; };
    const auto keep = [](S&, int) {};
    const auto count_row = [&](const char* label, const char* desc, const char* zero) {
        return Row{label, desc, {}, 0, 0, 0, "%.0f", 0, 1, nullptr, zero, nullptr, &count_max, none, keep, false, false};
    };
    Shown out;
    if (g_bag.stacks.empty()) {
        g_item_rows[0] = Row{"Item editor", g_bag.why, {kUnavailable[0], kUnavailable[1]}, 2, 0, 0, nullptr, 0, 0, nullptr, nullptr, nullptr, nullptr, none, keep, false, false};
    } else {
        for (int i = 0; i < stack_count(); ++i) g_labels[i] = stack_label(g_bag.stacks[i]);
        g_item_rows[0] = dynamic("Item", "The stack in your bag to change. The list is read when this screen opens.", &item_text, &item_max, none, keep);
        g_item_rows[1] = count_row("New count", "The count the stack gets when you leave this screen. Keep changes nothing. Items made this way are not earned: keep a backup of your save.", "Keep");
        out.stacks = kStackRows;
    }
    if (g_bag.max_stack && load_addable(c)) {   // max_stack: the bag can be edited, stacks or not
        Row* r = g_item_rows + out.stacks;
        r[0] = dynamic("Item list", "The part of the game's item list the next row shows, by item number.", &page_text, &page_max, none, keep);
        r[1] = dynamic("Item to add", "The item to put into your bag.", &add_text, &add_max, none, keep);
        r[2] = count_row("Add count", "How many go into your bag when you leave this screen, as far as there is room. None adds nothing. Items made this way are not earned: keep a backup of your save.", "None");
        out.add = kAddRows;
    }
    return out;
}

class ItemsTab final : public StaticTab {
public:
    ItemsTab() : StaticTab(RowList{g_item_rows, 1}) {}
    void open() override {
        shown_ = load_items(kernel::this_ctx());
        count_ = shown_.stacks + shown_.add;   // the count follows the bag
        StaticTab::open();
    }
    Shape shape(int i) const override {
        Shape s = StaticTab::shape(i);
        if (i == 0 && g_bag.stacks.empty()) s.use = Use::ReadOnly;   // the "Unavailable" row
        if (shown_.add && i == shown_.stacks) s.use = pages() > 1 ? Use::Rows : Use::ReadOnly;
        return s;
    }
    // The Item list row moved: its page is shown at once (nothing to save), from its first item.
    void pick(int i, int pos) override {
        ::Ctx* c = kernel::this_ctx();
        if (c && shown_.add && i == shown_.stacks) load_page(c, pos);
        cur[shown_.stacks] = orig[shown_.stacks] = g_page;
        cur[shown_.stacks + 1] = orig[shown_.stacks + 1] = 0;
    }
    // Each count is used once and goes back to "Keep" / "None". Nothing of play-mode Settings changes, so the rows' own (empty) setters
    // are not run.
    void commit(Apply&) override {
        ::Ctx* c = kernel::this_ctx();
        if (!g_bag.stacks.empty()) {
            const int count = cur[1];
            cur[1] = 0;
            if (c) change_stack(c, cur[0], count);
        }
        if (shown_.add) {
            const int item = cur[shown_.stacks + 1], count = cur[shown_.stacks + 2];
            cur[shown_.stacks + 2] = 0;
            if (c && count > 0 && item >= 0 && item < page_items()) item_edit::add_item(c, g_add_ids[g_page * kPage + item], static_cast<uint32_t>(count));
        }
    }

private:
    static void change_stack(::Ctx* c, int pick, int count) {
        if (count <= 0 || pick < 0 || pick >= stack_count()) return;
        item_edit::Stack& s = g_bag.stacks[pick];
        if (!item_edit::set_count(c, s, static_cast<uint32_t>(count))) return;
        s.count = static_cast<uint32_t>(count);
        g_labels[pick] = stack_label(s);
    }

    Shown shown_;
};

ItemsTab g_items_tab;

}  // namespace

TabModel& items_tab() { return g_items_tab; }

}  // namespace nxrt::games::pkp::options_detail
