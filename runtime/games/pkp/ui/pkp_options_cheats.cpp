// SPDX-License-Identifier: GPL-3.0-or-later
// In-game Options, the Cheats tab (pkp_options_model.h): the Cheats switch, then a row per cheat (pkp_cheats.h, pkp_unlocks.h,
// world/pkp_weather.h). The rows act on the save in memory at once, except "Add Life Coins", whose amount is added once when the screen
// commits. An unlock cannot be taken back, so its button asks once ("Press again"). While the cheats cannot run (switched off, at the
// title, Link Play) one read-only row says why. The screen's hooks run on the game thread, as the cheats ask.
#include <algorithm>
#include <cstdio>
#include <iterator>

#include "core/pkp_settings.h"
#include "nxrt/kernel.h"
#include "nxrt/qpc.h"
#include "ui/pkp_cheats.h"
#include "ui/pkp_options_model.h"
#include "ui/pkp_unlocks.h"
#include "world/pkp_weather.h"

namespace nxrt::games::pkp::options_detail {
namespace {

using cheats::Result;

constexpr uint32_t kCoins[] = {0, 1000, 5000, 10000, 50000, 100000, 500000};
constexpr const char* kUnavailable = "Unavailable";
constexpr const char* kWeathers[] = {"Game", "Clear", "Rain", "Press again"};   // weather::Kind, then the question
constexpr int kWeatherAsk = 3;
enum Button : int { Start, Again, Done, Nothing };               // a button's positions
constexpr const char* kButton[] = {"Start", "Press again", "Done", "No change"};

struct Cheat {
    const char* label;
    const char* desc;
    Result (*run)(::Ctx*);   // null: the coins and weather rows
    bool ask;
};
constexpr int kCoinsRow = 0, kWeatherRow = 3;
// clang-format off
constexpr Cheat kCheats[] = {
    {"Add Life Coins", "Adds this many Life Coins when you leave this screen.", nullptr, false},
    {"Refill ability PP", "Fills your PP to the most you have had since the game started.", &cheats::refill_pp, false},
    {"Fill bag stacks", "Raises every item in your bag to a full stack.", &cheats::fill_stacks, false},
    {"Weather", "Holds this weather, also in your save, until you choose Game. It asks first when the game's story may be holding the weather.", nullptr, false},
    {"Learn all recipes", "Learns every crafting recipe. This cannot be undone: back up your save first.", &unlocks::recipes, true},
    {"Complete item list", "Marks every item as found in your item list. You do not get the items. This cannot be undone: back up your save first.", &unlocks::items, true},
    {"Learn all moves", "Learns every move with its extras. This cannot be undone: back up your save first.", &unlocks::moves, true},
    {"Learn all emotes", "Learns every emote. This cannot be undone: back up your save first.", &unlocks::emotes, true},
    {"Unlock photo styles", "Unlocks every photo frame and filter. This cannot be undone: back up your save first.", &unlocks::photo_styles, true},
    {"Complete catalogue", "Fills in every creature, habitat and dish. This cannot be undone: back up your save first.", &unlocks::catalogue, true},
    {"Max friendship nearby", "Raises the creatures near you that you have met to their highest friendship. This cannot be undone: back up your save first.", &unlocks::friendship, true},
};
// clang-format on

class CheatButtons final : public TabModel {
public:
    int count() const override { return why_ ? 1 : static_cast<int>(std::size(kCheats)); }
    Shape shape(int i) const override {
        if (why_) return Shape{2, 0, 1, Use::ReadOnly};
        if (i == kCoinsRow) return Shape{0, 0, static_cast<int>(std::size(kCoins)) - 1, Use::Value};
        const int n = static_cast<int>(i == kWeatherRow ? std::size(kWeathers) : std::size(kButton));
        return Shape{static_cast<uint8_t>(n), 0, n - 1, Use::Press};
    }
    const char* label(int i) const override { return why_ ? "Cheats" : kCheats[i].label; }
    const char* desc(int i) const override { return why_ ? why_ : kCheats[i].desc; }
    bool restart(int) const override { return false; }
    const char* value_text(int i, int pos, char* out, size_t n) const override {
        if (why_) return kUnavailable;
        if (i == kWeatherRow) return kWeathers[std::clamp<int>(pos, 0, std::size(kWeathers) - 1)];
        if (i != kCoinsRow) return kButton[std::clamp<int>(pos, 0, std::size(kButton) - 1)];
        const uint32_t v = kCoins[std::clamp<int>(pos, 0, std::size(kCoins) - 1)];
        if (!v) return "None";
        std::snprintf(out, n, "%u,000", v / 1000);
        return out;
    }
    int def(int) const override { return 0; }

    void open() override {
        ::Ctx* c = kernel::this_ctx();
        why_ = !settings::get_bool(settings::Key::Cheats) ? "Switch Cheats on above, then start the game again."
               : c                                        ? cheats::why_not(c)
                                                          : "Not now.";
        for (int i = 0; i < kSlots; ++i) show(i, Start);
        if (!why_) show(kWeatherRow, static_cast<int>(weather::held()));
    }
    void commit(Apply&) override {
        if (why_ || cur[kCoinsRow] <= 0) return;
        const uint32_t amount = kCoins[std::min<int>(cur[kCoinsRow], std::size(kCoins) - 1)];
        cur[kCoinsRow] = 0;
        if (::Ctx* c = kernel::this_ctx()) cheats::add_coins(c, amount);
    }
    bool tap_presses(int i) const override { return TabModel::tap_presses(i) && (i != kWeatherRow || cur[i] == kWeatherAsk); }
    void press(int row, int pos) override {
        ::Ctx* c = kernel::this_ctx();
        if (why_ || !c) return;
        // One touch on a far value, or a held direction, sends a run of presses: only its first counts, so it never answers its own question.
        const double now = qpc::seconds();
        const bool same_run = now - last_press_ < kRunGap;
        last_press_ = now;
        if (same_run && (row != kWeatherRow || cur[kWeatherRow] == kWeatherAsk)) return;
        for (int i = kCoinsRow + 1; i < count(); ++i)   // another row's question is dropped
            if (i != row && i != kWeatherRow && cur[i] == Again) show(i, Start);
        if (row != kWeatherRow && cur[kWeatherRow] == kWeatherAsk) show(kWeatherRow, static_cast<int>(weather::held()));
        if (row == kWeatherRow) {
            press_weather(c, pos);
            return;
        }
        const Cheat& cheat = kCheats[row];
        if (!cheat.run) return;
        if (cheat.ask && cur[row] == Again && pos == Start) return show(row, Start);   // moved back: no
        if (cheat.ask && cur[row] != Again) return show(row, Again);
        show(row, cheat.run(c) == Result::Done ? Done : Nothing);
    }

private:
    // The row goes round through the question's position: left of Game is Rain, right of Rain is Game. A weather this run did not lock is
    // given back to the game after the question, never swapped for another at once.
    void press_weather(::Ctx* c, int pos) {
        using weather::Kind;
        const int was = cur[kWeatherRow];
        if (was != kWeatherAsk && weather::held() != Kind::Game && !weather::ours()) return show(kWeatherRow, kWeatherAsk);
        Kind k = Kind::Game;
        if (was != kWeatherAsk) k = pos == kWeatherAsk ? (was == 0 ? Kind::Rain : Kind::Game) : static_cast<Kind>(std::clamp(pos, 0, kWeatherAsk - 1));
        weather::set(c, k);
        show(kWeatherRow, static_cast<int>(weather::held()));
    }
    void show(int i, int pos) { cur[i] = orig[i] = pos; }

    static constexpr double kRunGap = 0.5;   // seconds: a touch's presses come about a tenth of a second apart
    double last_press_ = -kRunGap;
    const char* why_ = kUnavailable;   // why no cheat can run now; null: they can
};

constexpr Row kSwitch[] = {
    key_row("Cheats", "Buttons that change the save you play. Single-player only. Back up your save first.", settings::Key::Cheats),
};
// Switched off, the rows are gone at the next start: a weather this run holds goes back to the game now.
class CheatSwitch final : public StaticTab {
public:
    CheatSwitch() : StaticTab(rows_of(kSwitch)) {}
    void commit(Apply& a) override {
        if (orig[0] && !cur[0] && weather::ours())
            if (::Ctx* c = kernel::this_ctx()) weather::set(c, weather::Kind::Game);
        StaticTab::commit(a);
    }
};
CheatSwitch g_switch;
CheatButtons g_buttons;
JoinedTab g_cheats{g_switch, g_buttons};

}  // namespace

TabModel& cheats_tab() { return g_cheats; }

}  // namespace nxrt::games::pkp::options_detail
