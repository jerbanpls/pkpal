// SPDX-License-Identifier: GPL-3.0-or-later
// What's Missing (pkp_missing.h): "List" picks items, habitats, dishes or the Pokedex, "List Page" kPerPage of the missing ones; a read-only row
// each. A list is read when the player comes to the page or picks it, on the game thread: the save cannot change while Settings is open.
//
// Listed is what the game's own list would show (the tests are beside the addresses in pkp_layout.h) and what has a name in the player's
// language, so nothing unreal. Entries of a DLC the player does not have are left out: they cannot be got.
#include "ui/pkp_missing.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>

#include "core/pkp_guest.h"
#include "core/pkp_items.h"
#include "core/pkp_layout.h"
#include "core/pkp_tables.h"
#include "nxrt/kernel.h"
#include "nxrt/log.h"
#include "ui/pkp_cheats.h"
#include "ui/pkp_options_model.h"

namespace nxrt::games::pkp::options_detail {
namespace {

enum List : int { Items, Habitats, Dishes, Pokedex, kLists };
struct ListInfo {
    const char* name;
    const char* note;     // under a missing one; null: a dish, which gets its ingredients
    uint32_t last;        // the highest id
};
constexpr ListInfo kInfo[kLists] = {
    {"Items", "You have not had this item yet.", layout::kItemIdMax},
    {"Habitats", "You have not found this habitat yet.", layout::kHabitatMax},
    {"Dishes", nullptr, layout::kCookingMax},
    {"Pokedex", "Not in your Pokedex yet. The same name twice means two forms.", layout::kCreatureMax},
};
constexpr int kFirst = 2;                 // after List and Page
constexpr int kPerPage = kListRows - kFirst;
constexpr int kMaxPages = 256;            // a slider's positions; 211 pages would hold every item of 3.0.0

uint64_t g_base = 0;
uint32_t g_found[layout::kItemIdMax];     // the missing ones in the list's order: tab << 26 | number shown << 13 | id
uint32_t id_of(uint32_t key) { return key & 0x1fff; }
int number_of(uint32_t key) { return static_cast<int>(key >> 13 & 0x1fff); }

// A cooking record's items: the dish, two ingredients, the base (0 none).
struct Dish { uint16_t item[4] = {}; };
Dish dish(::Ctx* c, uint32_t id) {
    Dish d;
    if (const uint64_t row = tables::row(c, g_base, layout::kCookingTable, id)) guest::read(guest::deref(row + 8), d);
    return d;
}

void name(::Ctx* c, int list, uint32_t id, char* out, size_t len) {
    if (list == Items || list == Dishes) items::plain_name(c, g_base, list == Items ? id : dish(c, id).item[0], out, len);
    else guest::read_text(guest::call(c, g_base + (list == Habitats ? layout::kHabitatName : layout::kCreatureName), id), out, len);
}

class MissingTab final : public TabModel {
public:
    int count() const override { return !missing::on() ? 0 : save_ ? kFirst + page_len() : 1; }
    Shape shape(int i) const override {
        if (!save_ || i >= kFirst) return Shape{2, 0, 1, Use::ReadOnly};
        return Shape{0, 0, i == 0 ? kLists - 1 : std::max(1, pages() - 1), Use::Rows};   // a slider needs two positions
    }
    const char* label(int i) const override { return !save_ ? "What's Missing" : i == 0 ? "List" : i == 1 ? "List Page" : rows_[i - kFirst].name; }
    const char* desc(int i) const override {
        static char note[160];
        char* const end = note + sizeof note;
        if (!save_) return "Load your own world to see what it still lacks. Not in Link Play or on Cloud Islands.";
        if (i >= kFirst) return kInfo[list_].note ? kInfo[list_].note : rows_[i - kFirst].note;
        if (i == 1) return "Move left or right to see the other pages.";
        char* e = put_str(put_int(note, sizeof note, n_), end, " of ");
        e = put_int(e, static_cast<size_t>(end - e), listed_);
        put_str(e, end, " still missing. Move left or right to see items, habitats, dishes, or the Pokedex.");
        return note;
    }
    const char* value_text(int i, int pos, char* out, size_t n) const override {
        char* const end = out + n;
        if (!save_) return pos ? "" : "Not in Your World";
        if (i == 0) return pos >= 0 && pos < kLists ? kInfo[pos].name : "";
        if (i == 1) {
            char* e = put_int(put_str(out, end, "Page "), 12, pos + 1);
            put_int(put_str(e, end, " of "), 12, pages());
            return out;
        }
        if (pos) return "";
        if (list_ == Dishes) return "Not Cooked";
        put_int(put_str(out, end, "No. "), 12, number_of(g_found[page_ * kPerPage + i - kFirst]));
        return out;
    }
    int def(int) const override { return 0; }

    void open() override {
        save_ = 0;
        read_ = -1;
        list_ = page_ = 0;
        cur[0] = orig[0] = cur[1] = orig[1] = 0;
    }
    void enter() override {
        ::Ctx* c = kernel::this_ctx();
        if (!c || !missing::on()) return;
        save_ = cheats::own_save(c);
        if (save_ && !guest::ok(save_ + layout::kSaveListTabs, layout::kSaveDex - layout::kSaveListTabs)) save_ = 0;   // all that entry() reads
        if (!save_) return;
        if (read_ != list_) read_list(c);
        read_page(c);
    }
    void commit(Apply&) override {}
    bool restart(int) const override { return false; }
    void pick(int i, int pos) override {
        if (i == 0) list_ = std::clamp(pos, 0, kLists - 1);
        page_ = i == 0 ? 0 : std::clamp(pos, 0, pages() - 1);
        cur[0] = orig[0] = list_;
        cur[1] = orig[1] = page_;
        enter();
    }

private:
    struct Row {
        char name[96];
        char note[256];
    };

    int pages() const { return std::clamp((n_ + kPerPage - 1) / kPerPage, 1, kMaxPages); }
    int page_len() const { return std::clamp(n_ - page_ * kPerPage, 0, kPerPage); }

    // The entry's place in the list (g_found's key), 0 when the game does not list it; *had: the save has it.
    uint32_t entry(::Ctx* c, uint32_t id, bool* had) {
        const auto ask = [&](uint64_t fn, uint64_t a, uint64_t b = 0) { return static_cast<uint32_t>(guest::call(c, g_base + fn, a, b)); };
        const auto byte = [&](uint64_t at) { return guest::rd<uint8_t>(save_ + at); };
        if (list_ == Items) {
            const uint64_t rec = items::record(c, g_base, id);
            uint8_t kind = 0, group = 0;
            if (!rec || !guest::read(rec + layout::kItemCategory, kind) || !guest::read(rec + layout::kItemGroup, group)) return 0;
            if (kind < 1 || kind > kKinds || !kind_shown_[kind - 1] || group < 1 || group > 10 || !(ask(layout::kItemPackOpen, id) & 1)) return 0;
            *had = byte(layout::kSaveItemHistory + id) & 0x11;
            return id << 13 | id;
        }
        if (list_ == Dishes) {
            const uint32_t item = dish(c, id).item[0];
            if (item < 1 || item > layout::kItemIdMax || !(ask(layout::kItemPackOpen, item) & 1)) return 0;
            *had = byte(layout::kSaveCooking + id) & 1;
            return id << 13 | id;
        }
        const bool dex = list_ == Pokedex;
        const int number = static_cast<int>(ask(dex ? layout::kDexShownNumber : layout::kHabitatShownNumber, id));
        const uint32_t tab = ask(dex ? layout::kDexShownTab : layout::kHabitatShownTab, id) & 0xff;
        if (number < 1 || tab < 1 || tab > 4 || (tab > 2 && !(byte(layout::kSaveListTabs + tab - 3) & 2))) return 0;
        if (!(ask(layout::kPackOpen, ask(dex ? layout::kDexShownPack : layout::kHabitatShownPack, id) & 0xff) & 1)) return 0;
        *had = dex ? ask(layout::kDexKnown, id) & 1 : byte(layout::kHabitatHistory + id * layout::kHabitatHistorySize) & 2;   // bit 0 alone: only a hint of it
        return tab << 26 | static_cast<uint32_t>(number) << 13 | id;
    }

    void read_list(::Ctx* c) {
        n_ = listed_ = 0;
        read_ = list_;
        for (uint32_t k = 0; k < kKinds; ++k) kind_shown_[k] = guest::call(c, g_base + layout::kItemCategoryShown, k + 1) & 1;
        for (uint32_t id = 1; id <= kInfo[list_].last; ++id) {
            bool had = false;
            char first[2];
            const uint32_t key = entry(c, id, &had);
            if (key) name(c, list_, id, first, sizeof first);
            if (!key || !first[0]) continue;
            ++listed_;
            if (!had) g_found[n_++] = key;
        }
        std::sort(g_found, g_found + n_);
        NXLOG_I("missing", "%s: %d of %d missing", kInfo[list_].name, n_, listed_);
    }

    void read_page(::Ctx* c) {
        char text[256];
        for (int r = 0; r < page_len(); ++r) {
            Row& row = rows_[r];
            const uint32_t id = id_of(g_found[page_ * kPerPage + r]);
            name(c, list_, id, row.name, sizeof row.name);
            if (row.name[0] >= 'a' && row.name[0] <= 'z') row.name[0] -= 'a' - 'A';
            if (list_ != Dishes) continue;
            const Dish d = dish(c, id);
            char* const end = row.note + sizeof row.note;
            char* e = put_str(row.note, end, "Not cooked yet. Made with: ");
            const char* between = "";
            for (int k = 1; k < 4; ++k) {
                if (!d.item[k]) continue;
                items::plain_name(c, g_base, d.item[k], text, sizeof text);
                e = put_str(put_str(e, end, between), end, text);
                between = ", ";
            }
            put_str(e, end, ".");
        }
    }

    static constexpr uint32_t kKinds = 20;   // item categories
    uint64_t save_ = 0;                      // the save root; 0: not in the player's own world
    int list_ = 0, page_ = 0;
    int read_ = -1;                          // the list g_found holds, -1 none
    int n_ = 0, listed_ = 0;                 // how many are missing, and of how many
    bool kind_shown_[kKinds] = {};
    Row rows_[kPerPage] = {};
};

MissingTab g_missing;

void install(const FeatureInstall& in) {
    g_base = in.base;
    NXLOG_I("missing", "%s", missing::on() ? "on" : "off");
}

}  // namespace

TabModel& missing_tab() { return g_missing; }

}  // namespace nxrt::games::pkp::options_detail

namespace nxrt::games::pkp {
const Feature kMissingFeature = {.name = "missing", .install = &options_detail::install};
}  // namespace nxrt::games::pkp
