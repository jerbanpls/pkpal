// SPDX-License-Identifier: GPL-3.0-or-later
// Play mode: where its settings files are (nxrt/play.h). Header-only on the configuration (nxrt/config.h), so the settings service in the
// core library (the [tweaks] language at start, services/common.cpp) and play mode in the graphics library read the keys one way.
#pragma once
#include <cwchar>
#include <filesystem>
#include <string>
#include <system_error>

#include "nxrt/config.h"

namespace nxrt::play {

// Where the settings live: [play] controls, and [play] player_controls when it names another file (else `player` is empty).
struct SettingsFiles {
    std::string shared;
    std::string player;
    bool split() const { return !player.empty(); }
};

// From the configuration alone (nothing is loaded). A player_controls that names the shared file itself (another spelling counts) is no
// second file: split screen gives windows 2-4 a whole controls.ini of their own that way (launcher coop_launch.rs).
inline SettingsFiles settings_files() {
    namespace fs = std::filesystem;
    SettingsFiles f;
    f.shared = config_get_str("play", "controls", "controls.ini");
    f.player = config_get_str("play", "player_controls", "");
    if (!f.player.empty()) {
        std::error_code ec;
        const fs::path a = fs::absolute(fs::path(f.player), ec).lexically_normal(), b = fs::absolute(fs::path(f.shared), ec).lexically_normal();
#ifdef _WIN32
        const bool same = _wcsicmp(a.c_str(), b.c_str()) == 0;
#else
        const bool same = a == b;
#endif
        if (same) f.player.clear();
    }
    return f;
}

}  // namespace nxrt::play
