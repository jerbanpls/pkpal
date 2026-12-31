// SPDX-License-Identifier: GPL-3.0-or-later
// Game layer: the cheats of the Settings screen's Cheats tab (pkp_options_cheats.cpp, the only caller), [pkp] cheats, off by default. Each
// is a button: it acts once, on the save in memory, on the game thread. All of them go through save(), so none runs at the title, in
// Link Play or on another game version. The unlocks are pkp_unlocks.h, the weather world/pkp_weather.h.
#pragma once
#include <cstdint>

#include "core/pkp_feature.h"

namespace nxrt::games::pkp {

extern const Feature kCheatsFeature;

namespace cheats {

enum class Result : uint8_t {
    Done,      // the save changed
    Nothing,   // it already was so
    Refused,   // not now (save() said no) or the game's data could not be read: nothing was written
};

// Null when the cheats can run now, else why not, as a sentence for the player ("This works in single-player only.").
const char* why_not(::Ctx* c);
// The same without the Cheats switch: null when the player is in their own world, alone.
const char* not_own_world(::Ctx* c);
// The save root while not_own_world says null, else 0.
uint64_t own_save(::Ctx* c);
// The save root for a cheat called `what`, or 0 when it must not run (why_not); a refusal is logged.
uint64_t save(::Ctx* c, const char* what);

Result add_coins(::Ctx* c, uint32_t amount);   // Life Coins, up to the game's own limit
Result refill_pp(::Ctx* c);                    // the ability PP, to the highest value seen since the game started
Result fill_stacks(::Ctx* c);                  // every item the bag holds, to the game's largest stack

}  // namespace cheats

}  // namespace nxrt::games::pkp
