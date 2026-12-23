// SPDX-License-Identifier: GPL-3.0-or-later
// In-game Options, the Online tab (pkp_options_model.h): Online events ([pkp] online_events, read by the network services at start
// through game::Info::report_online). A plain table of rows, like the other PC tabs.
#include "ui/pkp_options_model.h"

namespace nxrt::games::pkp::options_detail {
namespace {

// clang-format off
constexpr Row kOnline[] = {
    key_row("Online events", "Tells the game it has an internet connection, so events that need one the first time, such as Apples to Applin, can start. Nothing is sent, and the game's other online services still do not work.", settings::Key::OnlineEvents),
};
// clang-format on

StaticTab g_online{rows_of(kOnline)};

}  // namespace

TabModel& online_tab() { return g_online; }

}  // namespace nxrt::games::pkp::options_detail
