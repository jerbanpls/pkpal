// SPDX-License-Identifier: GPL-3.0-or-later
// Game layer: achievements ([pkp] achievements, off by default). Each is a goal read from the save in memory; nothing in the game or the save
// is changed and nothing is sent. What was earned is kept beside the save (achievements.ini), which the launcher and the phone app show.
#pragma once
#include <cstdint>

#include "core/pkp_feature.h"

namespace nxrt::games::pkp {

extern const Feature kAchievementsFeature;

namespace achievements {

struct Entry {
    const char* id;      // its key in achievements.ini: never changes
    const char* title;
    const char* goal;    // one sentence
    uint32_t target;
};

int count();
const Entry& at(int i);
uint32_t progress(int i);   // as last read, at most the target; 0 before a save is loaded
bool earned(int i);

}  // namespace achievements

}  // namespace nxrt::games::pkp
