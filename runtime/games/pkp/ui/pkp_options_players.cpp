// SPDX-License-Identifier: GPL-3.0-or-later
// The Players & Online tab: a next-start player request and the existing Online model. Profiles stay owned by the launch supervisor.
#include "ui/pkp_options_model.h"
#include "ui/pkp_player_session.h"

#include <algorithm>

#include "nxrt/log.h"
#include "nxrt/notices.h"

namespace nxrt::games::pkp::options_detail {
namespace {

constexpr int kPlayerRows = 2;

class PlayersTab final : public TabModel {
    player_session::List list_;
    TabModel& online() const { return online_tab(); }
    bool available() const { return !list_.players.empty(); }
public:
    int count() const override { return kPlayerRows + online().count(); }
    Shape shape(int i) const override {
        if (i >= kPlayerRows) return online().shape(i - kPlayerRows);
        if (i == 0 || !available()) return {0, 0, 0, Use::ReadOnly};
        return {0, 0, static_cast<int>(list_.players.size()) - 1, list_.players.size() > 1 ? Use::Value : Use::ReadOnly};
    }
    const char* label(int i) const override {
        return i >= kPlayerRows ? online().label(i - kPlayerRows) : i == 0 ? "Current player" : "Player for next start";
    }
    const char* desc(int i) const override {
        if (i >= kPlayerRows) return online().desc(i - kPlayerRows);
        if (!available()) return list_.error.c_str();
        return i == 0 ? "The player whose save and settings this game is using."
            : "Apply to choose who plays next. Save and close the game normally, then start it again. A crash discards the choice. Your current save and player do not change while the game runs.";
    }
    bool restart(int i) const override { return i >= kPlayerRows && online().restart(i - kPlayerRows); }
    const char* value_text(int i, int pos, char* out, size_t n) const override {
        if (i >= kPlayerRows) return online().value_text(i - kPlayerRows, pos, out, n);
        if (!available()) return "Unavailable";
        const int index = i == 0 ? list_.active : std::clamp(pos, 0, static_cast<int>(list_.players.size()) - 1);
        return list_.players[index].name.c_str();
    }
    int def(int i) const override { return i >= kPlayerRows ? online().def(i - kPlayerRows) : list_.active; }
    void open() override {
        list_ = player_session::read();
        online().open();
        cur[0] = orig[0] = list_.active;
        cur[1] = orig[1] = list_.next;
        for (int i = 0; i < online().count(); ++i) cur[i + kPlayerRows] = orig[i + kPlayerRows] = online().cur[i];
    }
    void commit(Apply& a) override {
        if (available() && cur[1] != orig[1]) {
            std::string error;
            if (!player_session::request(list_, cur[1], &error)) {
                cur[1] = orig[1];
                NXLOG_W("pkp", "player session: could not queue next player: %s", error.c_str());
                notices::post("pkp.players", "Could not choose the next player: " + error, 8);
            }
        }
        for (int i = 0; i < online().count(); ++i) online().cur[i] = cur[i + kPlayerRows];
        online().commit(a);
    }
    void accept() override { TabModel::accept(); online().accept(); }
    void revert() override { TabModel::revert(); online().revert(); }
};

PlayersTab g_players;

}  // namespace

TabModel& players_tab() { return g_players; }

}  // namespace nxrt::games::pkp::options_detail
