// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKP2NX contributors
// Longer Food Power-Ups: a meal's power-up lasts 2, 3, or 5 times as many uses of the move.
//
// A power-up has no clock: the game counts uses.
//  * 0x60ddc0 is a meal's effect (moves 1, 3, 4, 5, and 10: Leafage, Water Gun, Rock Smash, Cut, Surf). Its call at 0x60e3b4 is the one call
//    of 0x329720 (x0 the player's ability part, w1 the move, w2 the uses from the item's data, w3 the stronger kind).
//  * 0x329720 writes the save's own fields: with w2 above the most uses so far (u16, layout::kSkillUsesMax) both that and the uses
//    left (u32, layout::kSkillUses) become w2; else w2 is added to the uses left, up to that most.
//  * 0x323d28 takes the uses off. At 0 it clears the power-up and its most uses.
// So a longer power-up is only a larger number in the game's own fields: with the row off it runs out like any other, and the next meal
// after that gives the game's own amount.
#include "mods/pkp_power_ups.h"

#include "core/pkp_guest.h"
#include "core/pkp_layout.h"
#include "core/pkp_settings.h"
#include "nxrt/log.h"

namespace nxrt::games::pkp {
namespace {

constexpr uint64_t kGivePowerUp = M(0x60e3b4);
constexpr uint32_t kMostUses = 0xffff;   // the most uses are saved as a u16

uint64_t g_base;

int hook_give(::Ctx* c, uint64_t, void*) {
    const uint32_t times = settings::live_int(settings::Key::LongPowerUps);
    const uint32_t uses = static_cast<uint32_t>(c->x[2]);
    if (times <= 1 || !uses || uses > kMostUses || (guest::call(c, g_base + layout::kIsOnline, 0) & 1)) return 0;
    c->x[2] = uses * times < kMostUses ? uses * times : kMostUses;
    NXLOG_I("pkp", "longer power-ups: move %u, %u -> %u uses", static_cast<unsigned>(c->x[1] & 0xff), uses, static_cast<unsigned>(c->x[2]));
    return 0;
}

void install(const FeatureInstall& in) {
    g_base = in.base;
    in.hooks.add_mid(in.base + kGivePowerUp, &hook_give);
}

}  // namespace
const Feature kPowerUpsFeature = {.name = "long_power_ups", .install = &install};

}  // namespace nxrt::games::pkp
