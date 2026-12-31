// SPDX-License-Identifier: GPL-3.0-or-later
// Longer days (pkp_day_length.cpp): the in-game day lasts longer (the game's clock runs slower).
// Setting: Key::DayLength ([pkp] day_length, percent of a normal day, 100 = the game's own); single player only, never at the title.
#pragma once
#include <cstdint>

#include "core/pkp_feature.h"

namespace nxrt::games::pkp::day_length {

constexpr int kMaxPercent = 300;

// The clock speed to ask for (percent of a normal day's length; 100: the game's own): the setting while a world is loaded (not the title)
// and no Link Play session is open; 100 otherwise.
inline uint32_t wanted(int setting, bool in_world, bool online) {
    if (!in_world || online || setting <= 100) return 100;
    return static_cast<uint32_t>(setting > kMaxPercent ? kMaxPercent : setting);
}

extern const Feature kDayLengthFeature;

}  // namespace nxrt::games::pkp::day_length
