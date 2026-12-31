// SPDX-License-Identifier: GPL-3.0-or-later
// In-game Options: what a tab is to the screen (pkp_options.cpp). A tab is a TabModel: its rows (label, description, widget, value texts),
// their values while the screen is open (cur / orig, one per slot) and what happens when a row moves, the screen commits or it discards.
// pkp_options.cpp keeps only the slot state machine and the game's hooks and asks the model. StaticTab serves the constexpr Row tables
// (pkp_options_internal.h); the Time, Events and Items tabs are their own models.
#pragma once
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <vector>

#include "ui/pkp_options_internal.h"

namespace nxrt::games::pkp::options_detail {

// What happens when a row's value moves (the game's store, 0x100b920).
enum class Use : uint8_t {
    Value,      // the game stores it; it takes effect when the screen commits
    Live,       // the same, and preview() shows it at once
    Capture,    // moving it starts a key capture for capture() (pkp_options_capture.h); the client saves the key at once
    Press,      // a button: press() acts at once and sets the tab's values; the screen rebuilds the list, the game's store is skipped
    ReadOnly,   // shows a value; the game's store is skipped, nothing changes
    Rows,       // moving it changes the tab's own rows (pick()): the screen rebuilds the list
};

// The game's widget for a row: a choice of 2..4 named values, or a slider over lo..hi (0..255; the record holds bytes).
struct Shape {
    uint8_t choices = 0;   // 2..4: a choice; 0: a slider
    int lo = 0, hi = 0;    // a choice: 0..choices-1
    Use use = Use::Value;
};

// Built by the screen when it commits: the play-mode Settings with every tab's changes, applied once at the end.
struct Apply {
    S s;
    bool changed = false;   // a row of play-mode Settings changed: play::apply_settings(s)
};

class TabModel {
public:
    int cur[kSlots] = {}, orig[kSlots] = {};   // the positions: cur as the screen shows them, orig as in force (a slot per row)

    virtual ~TabModel() = default;
    virtual int count() const = 0;   // rows shown, at most kDirtySlot
    virtual Shape shape(int i) const = 0;
    virtual const char* label(int i) const = 0;
    virtual const char* desc(int i) const = 0;
    virtual bool restart(int i) const = 0;   // " Applies after a restart." after the description
    // A slider's text at a position, or a choice's value name (pos 0..choices-1). May write to out, or return a string the tab owns
    // (valid until its rows change).
    virtual const char* value_text(int i, int pos, char* out, size_t n) const = 0;
    virtual int def(int i) const = 0;   // the record's default position
    virtual CaptureClient* capture(int) const { return nullptr; }   // Use::Capture: who takes the key

    virtual void open() = 0;                                      // the screen opened: cur = orig = the values in force
    virtual void enter() {}                                       // it comes on screen after open: a page, or rows a switch brought
    virtual void commit(Apply& a) = 0;                            // the screen commits: the changed rows take effect
    virtual void accept() { for (int i = 0; i < kSlots; ++i) orig[i] = cur[i]; }   // after every tab's commit
    virtual void revert() { for (int i = 0; i < kSlots; ++i) cur[i] = orig[i]; }   // the screen discards
    virtual void preview(int, int) {}                             // Use::Live: row i moved to pos (cur holds it already)
    virtual void press(int, int) {}                               // Use::Press: row i was pressed (sets cur and orig itself)
    // Use::Press: a tap on the value row i shows presses it. Not for a row whose values are a choice, where that tap picks what is on already.
    virtual bool tap_presses(int i) const { return shape(i).use == Use::Press && shape(i).choices; }
    virtual void pick(int, int) {}                                // Use::Rows: row i moved to pos; the rows may change
    // Changes the vector does not show while this tab is the one on screen (rows of the tab that are not on screen now).
    virtual bool hidden_changes() const { return false; }

    bool changed() const {
        for (int i = 0; i < count(); ++i)
            if (cur[i] != orig[i]) return true;
        return hidden_changes();
    }
};

// The constexpr Row tables (pkp_options_rows.cpp): a row of play-mode Settings (Row::get / Row::set) or of a [pkp] key (Row::key).
class StaticTab : public TabModel {
public:
    explicit StaticTab(RowList r, void (*on_open)() = nullptr)
        : all_(r), filtered_(std::any_of(r.rows, r.rows + r.count, [](const Row& x) { return x.shown != nullptr; })), rows_(r.rows), count_(r.count),
          on_open_(on_open) {
        pick_rows();
    }

    int count() const override { return count_; }
    Shape shape(int i) const override;
    const char* label(int i) const override { return rows_[i].label; }
    const char* desc(int i) const override { return rows_[i].desc; }
    bool restart(int i) const override { return rows_[i].restart; }
    const char* value_text(int i, int pos, char* out, size_t n) const override;
    int def(int i) const override;
    CaptureClient* capture(int i) const override { return rows_[i].capture; }
    void open() override;
    void commit(Apply& a) override;
    void revert() override;
    void preview(int i, int pos) override;

protected:
    // Rows with a shown() predicate that says no are left out (a copy of the others). Asked when the tab is made and again at every
    // open (a predicate may read what is known only once the game runs: a touch screen). A table with no shown() row is used in place
    // and never touched here, so a subclass that sets its own row count (the Items tab) keeps it.
    void pick_rows() {
        if (!filtered_) return;
        shown_.clear();
        for (int i = 0; i < all_.count; ++i)
            if (!all_.rows[i].shown || all_.rows[i].shown()) shown_.push_back(all_.rows[i]);
        rows_ = shown_.data();
        count_ = static_cast<int>(shown_.size());
    }

    RowList all_;
    bool filtered_;   // a row of all_ has a shown() predicate
    const Row* rows_;
    int count_;
    void (*on_open_)();
    std::vector<Row> shown_;   // the rows on this machine, when some are left out
};

// Two models' rows on one tab, the first's then the second's (game 3.0.0's tab bar has no cell for every tab of ours: pkp_options.cpp).
// The screen reads and writes this tab's cur / orig; they are copied to the two models before, and back after, every call that reads or
// changes theirs. Rows past kDirtySlot are not shown.
class JoinedTab final : public TabModel {
public:
    JoinedTab(TabModel& first, TabModel& second) : a_(first), b_(second) {}

    int count() const override { return std::min(a_.count() + b_.count(), kDirtySlot); }
    Shape shape(int i) const override { return in_a(i) ? a_.shape(i) : b_.shape(i - a_.count()); }
    const char* label(int i) const override { return in_a(i) ? a_.label(i) : b_.label(i - a_.count()); }
    const char* desc(int i) const override { return in_a(i) ? a_.desc(i) : b_.desc(i - a_.count()); }
    bool restart(int i) const override { return in_a(i) ? a_.restart(i) : b_.restart(i - a_.count()); }
    const char* value_text(int i, int pos, char* out, size_t n) const override {
        return in_a(i) ? a_.value_text(i, pos, out, n) : b_.value_text(i - a_.count(), pos, out, n);
    }
    int def(int i) const override { return in_a(i) ? a_.def(i) : b_.def(i - a_.count()); }
    CaptureClient* capture(int i) const override { return in_a(i) ? a_.capture(i) : b_.capture(i - a_.count()); }

    void open() override;
    void enter() override;
    void commit(Apply& x) override;
    void accept() override;
    void revert() override;
    void preview(int i, int pos) override;
    void press(int i, int pos) override;
    bool tap_presses(int i) const override { return in_a(i) ? a_.tap_presses(i) : b_.tap_presses(i - a_.count()); }
    void pick(int i, int pos) override;
    bool hidden_changes() const override { return a_.hidden_changes() || b_.hidden_changes(); }

private:
    bool in_a(int i) const { return i < a_.count(); }
    void push();   // this tab's cur / orig into the two models
    void pull();   // and back

    TabModel& a_;
    TabModel& b_;
};

// Several models as the pages of one tab: the first row picks the page, the rows after it are that page's. A page keeps its changes while
// another one is on screen, and all of them take effect when the screen commits.
constexpr int kPageRows = kDirtySlot - 1;   // the most rows a page shows
constexpr int kListRows = kPageRows - 1;    // and a list under its own switch
class PagedTab final : public TabModel {
public:
    struct Page {
        const char* name;
        TabModel& model;
    };
    template <size_t N>
    explicit PagedTab(const Page (&pages)[N]) : pages_(pages), n_(static_cast<int>(N)) {}

    int count() const override { return 1 + std::min(now().count(), kPageRows); }
    Shape shape(int i) const override { return i ? now().shape(i - 1) : Shape{0, 0, n_ - 1, Use::Rows}; }
    const char* label(int i) const override { return i ? now().label(i - 1) : "Page"; }
    const char* desc(int i) const override { return i ? now().desc(i - 1) : "Move left or right to see the other pages. Your changes on every page are kept."; }
    bool restart(int i) const override { return i && now().restart(i - 1); }
    const char* value_text(int i, int pos, char* out, size_t n) const override {
        return i ? now().value_text(i - 1, pos, out, n) : pages_[std::clamp(pos, 0, n_ - 1)].name;
    }
    int def(int i) const override { return i ? now().def(i - 1) : 0; }
    CaptureClient* capture(int i) const override { return i ? now().capture(i - 1) : nullptr; }

    void open() override;
    void enter() override;
    void commit(Apply& x) override;
    void accept() override;
    void revert() override;
    void preview(int i, int pos) override;
    void press(int i, int pos) override;
    bool tap_presses(int i) const override { return i && now().tap_presses(i - 1); }
    void pick(int i, int pos) override;
    bool hidden_changes() const override;

private:
    TabModel& now() const { return pages_[page_].model; }
    void push();   // this tab's cur / orig into the page on screen
    void pull();   // and back

    const Page* pages_;
    int n_, page_ = 0;
};

// One touch on a far value, or a held direction, sends a run of presses about a tenth of a second apart: only the first of a run counts.
class PressRun {
public:
    bool repeats();

private:
    double last_ = -1.0;
};

// Buttons: each runs at once and then shows what came of it.
struct Action {
    const char* label;
    const char* desc;
    settings::Key needs;             // it works only while this switch is on
    bool (*run)(::Ctx*);             // true: it changed something
    const char* (*result)();         // what came of it, in a few words; null: "Done" or "No Change"
};
class ActionRows final : public TabModel {
public:
    template <size_t N>
    explicit ActionRows(const Action (&a)[N]) : actions_(a), n_(static_cast<int>(N)) {}

    int count() const override { return n_; }
    Shape shape(int) const override { return Shape{2, 0, 1, Use::Press}; }
    const char* label(int i) const override { return actions_[i].label; }
    const char* desc(int i) const override { return actions_[i].desc; }
    bool restart(int) const override { return false; }
    const char* value_text(int i, int pos, char*, size_t) const override { return !pos ? "Start" : result_[i] ? result_[i] : ""; }
    int def(int) const override { return 0; }
    void open() override;
    void commit(Apply&) override {}
    void press(int i, int pos) override;

private:
    const Action* actions_;
    int n_;
    const char* result_[kSlots] = {};
    PressRun run_;
};

// Text in a fixed buffer: s, or v in decimal, at out (end: the buffer's end), always ended with a 0. Returns where it ends.
inline char* put_str(char* out, char* end, const char* s) {
    while (*s && out < end - 1) *out++ = *s++;
    *out = 0;
    return out;
}
inline char* put_int(char* out, size_t n, int v) {
    char tmp[16];
    std::snprintf(tmp, sizeof tmp, "%d", v);
    return put_str(out, out + n, tmp);
}

// ---- the tabs that are their own models ----
TabModel& gameplay_tab();     // pkp_options_mods.cpp: the gameplay mods, by pages
TabModel& inventory_tab();    // pkp_options_mods.cpp: boxes and crafting, the item editor, the item finder
TabModel& all_cheats_tab();   // pkp_options_mods.cpp: the Cheats tab's pages
TabModel& progress_tab();     // pkp_options_mods.cpp: the achievements, What's Missing, the Daily Checklist
TabModel& item_finder_tab();  // pkp_options_item_finder.cpp: which boxes hold an item
TabModel& missing_tab();      // pkp_missing.cpp: what the save still lacks, by name
TabModel& checklist_tab();    // pkp_options_checklist.cpp: what is left to do today
TabModel& time_tab();     // pkp_options_time.cpp: the game clock, applied when the screen commits
TabModel& events_tab();   // pkp_options_time.cpp: an event to pick and a button that moves the clock to it, and the Time rows with it, at once
TabModel& cheats_tab();   // pkp_options_cheats.cpp: the Cheats switch, then a button per cheat (pkp_cheats.h, pkp_unlocks.h, pkp_weather.h)
TabModel& achievements_tab();  // pkp_options_achievements.cpp: the Achievements switch, then the list, a page at a time (pkp_achievements.h)
TabModel& players_tab();  // pkp_options_players.cpp: current player, next-start player and the Online model
TabModel& online_tab();   // pkp_options_online.cpp: the Online events switch
TabModel& items_tab();    // pkp_options_items.cpp: a stack of the bag and its new count, written to the bag when the screen commits

}  // namespace nxrt::games::pkp::options_detail
