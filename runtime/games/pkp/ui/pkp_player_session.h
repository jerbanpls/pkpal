// SPDX-License-Identifier: GPL-3.0-or-later
// The launcher's per-process profile snapshot and next-start request (launcher/player_session.rs). No profile or save files are opened here.
#pragma once
#include <filesystem>
#include <string>
#include <vector>

namespace nxrt::games::pkp::player_session {

struct Player { std::string id, name; };
struct List {
    std::vector<Player> players;
    int active = 0, next = 0;
    std::filesystem::path directory;
    std::string error;
};

List read();
bool request(const List& list, int index, std::string* error);

}  // namespace nxrt::games::pkp::player_session
