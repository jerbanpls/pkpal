// SPDX-License-Identifier: GPL-3.0-or-later
// In-game Options, the Item Finder page (pkp_options_model.h): a page of the items the town's boxes hold, the item, then a read-only row
// for each box that holds it (pkp_item_finder.h). The screen always opens on another page, so the items are read by the time this one
// shows (enter()).
#include "nxrt/kernel.h"
#include "ui/pkp_item_finder.h"
#include "ui/pkp_options_model.h"

namespace nxrt::games::pkp::options_detail {
namespace {

using item_finder::Box;
using item_finder::Where;

constexpr int kFirst = 2;      // after Page and Item
constexpr int kPerPage = 50;
static_assert(kFirst + item_finder::kShown <= kListRows);

constexpr const char* kValue[] = {"Ahead", "Ahead Right", "Right", "Behind Right", "Behind", "Behind Left", "Left", "Ahead Left",
                                  "In a Building", "Outdoors", "In Every Town"};
constexpr const char* kText[] = {"ahead", "ahead to the right", "to the right", "behind to the right", "behind", "behind to the left",
                                 "to the left", "ahead to the left"};

class ItemFinderTab final : public TabModel {
public:
    int count() const override { return !item_finder::on() ? 0 : items() ? kFirst + found_.shown : 1; }
    Shape shape(int i) const override {
        if (!items() || i >= kFirst) return Shape{2, 0, 1, Use::ReadOnly};
        const int last = i == 0 ? pages() - 1 : page_len() - 1;
        return Shape{0, 0, last > 0 ? last : 1, Use::Rows};   // a slider needs two positions
    }
    const char* label(int i) const override {
        if (!items()) return "Items";
        if (i < kFirst) return i == 0 ? "Item List" : "Item";
        static char text[72];
        char* const end = text + sizeof text;
        const Box& b = found_.box[i - kFirst];
        put_int(put_str(put_str(text, end, b.name), end, ": "), 12, static_cast<int>(b.count));
        return text;
    }
    const char* desc(int i) const override {
        static char text[200];
        char* const end = text + sizeof text;
        const auto number = [&](char* e, int v) { return put_int(e, static_cast<size_t>(end - e), v); };
        if (!items()) return ready_ ? "Nothing was found in this town's boxes." : "Item Finder works in your own towns, not in Link Play or on an island.";
        if (i == 0) {
            char* e = put_str(put_str(text, end, "What this town's boxes hold, by name. This page: "), end, from_);
            put_str(put_str(put_str(e, end, " to "), end, to_), end, ".");
            return text;
        }
        if (i == 1) {
            char* e = put_str(number(text, static_cast<int>(found_.total)), end, " in ");
            e = put_str(number(e, found_.boxes), end, found_.boxes == 1 ? " box." : " boxes, nearest first.");
            if (found_.boxes > found_.shown) put_str(number(put_str(e, end, " The list shows "), found_.shown), end, ".");
            return text;
        }
        const Box& b = found_.box[i - kFirst];
        if (b.where == Where::EveryTown) return "The same items are in it in every town.";
        if (b.where == Where::Indoors) return "This box is inside a building you are not in.";
        if (b.where == Where::Outdoors) return "This box is outdoors.";
        char* e = put_str(number(text, static_cast<int>(b.blocks)), end, b.blocks == 1 ? " block " : " blocks ");
        e = put_str(e, end, kText[static_cast<int>(b.where)]);
        if (b.up) e = put_str(number(put_str(e, end, ", "), b.up > 0 ? b.up : -b.up), end, b.up > 0 ? " higher" : " lower");
        put_str(e, end, ". Ahead is where the camera looks.");
        return text;
    }
    const char* value_text(int i, int pos, char* out, size_t n) const override {
        char* const end = out + n;
        if (!items()) return pos ? "" : ready_ ? "None Found" : "Not in Your Town";
        if (i == 0) {
            char* e = put_int(put_str(out, end, "Page "), 12, pos + 1);
            put_int(put_str(e, end, " of "), 12, pages());
            return out;
        }
        if (i == 1) {
            if (::Ctx* c = kernel::this_ctx(); c && pos < page_len()) item_finder::name(c, item_finder::item(page_ * kPerPage + pos), out, n);
            else put_str(out, end, "-");
            return out;
        }
        if (pos) return "";
        const Box& b = found_.box[i - kFirst];
        char* e = out;
        if (b.where < Where::Indoors) e = put_str(put_int(out, n, static_cast<int>(b.blocks)), end, " ");
        put_str(e, end, kValue[static_cast<int>(b.where)]);
        return out;
    }
    int def(int) const override { return 0; }

    void open() override {
        if (item_finder::on()) item_finder::start();
        ready_ = false;
        select(0, 0);
    }
    void commit(Apply&) override {}
    bool restart(int) const override { return false; }
    void pick(int i, int pos) override {
        if (i == 0) select(pos < pages() ? pos : pages() - 1, 0);
        else select(page_, pos);
        enter();
    }
    // What the rows say.
    void enter() override {
        ::Ctx* c = kernel::this_ctx();
        if (!c || !item_finder::on()) return;
        ready_ = item_finder::ready(c);
        select(page_, cur[1]);
        if (!items()) return;
        const int first = page_ * kPerPage;
        item_finder::name(c, item_finder::item(first), from_, sizeof from_);
        item_finder::name(c, item_finder::item(first + page_len() - 1), to_, sizeof to_);
        item_finder::find(c, item_finder::item(first + cur[1]), &found_);
    }

private:
    int items() const { return ready_ ? item_finder::items() : 0; }
    int pages() const { return items() ? (items() + kPerPage - 1) / kPerPage : 1; }
    int page_len() const { const int left = items() - page_ * kPerPage; return left < kPerPage ? left : kPerPage; }
    void select(int page, int item) {
        page_ = page < 0 ? 0 : page;
        const int last = page_len() - 1;
        cur[0] = orig[0] = page_;
        cur[1] = orig[1] = item > last ? (last > 0 ? last : 0) : item;
    }

    bool ready_ = false;
    int page_ = 0;
    char from_[48] = {}, to_[48] = {};
    item_finder::Found found_ = {};
};

ItemFinderTab g_item_finder;

}  // namespace

TabModel& item_finder_tab() { return g_item_finder; }

}  // namespace nxrt::games::pkp::options_detail
