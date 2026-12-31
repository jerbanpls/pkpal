// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKP2NX contributors
// Free Crafting: the crafting screen needs and takes no materials.
//
// How the game does it (main 3.0.0, read in the code):
//  * layout::kCraftableCount (w0 player, w1 recipe, w2 1) -> w0: how many can be made, from the bag and the station's boxes, 99 at most
//    (0xb9bb18). Only the crafting screen asks, at two places that have checked the recipe already: the recipe's state (0xb9b6c4, 0 =
//    grayed out; the list 0xfec494 and the A button 0xfe9fd0 read it) and the most the amount picker offers (0xfea018). That the
//    recipe is learned and that the bag has room are other checks, before this one, and stay.
//  * layout::kCraftExecute: with bit 0 of w3 clear it does not call 0x7d654c, which takes the materials (0x7d5e1c), and gives the item as
//    always (0x7d5e58).
// Link Play: off. There the host checks a visitor's materials itself (0x238268).
#include "core/pkp_feature.h"
#include "core/pkp_guest.h"
#include "core/pkp_layout.h"
#include "core/pkp_settings.h"
#include "nxrt/log.h"

namespace nxrt::games::pkp {
namespace {

constexpr uint64_t kMost = 99;   // the game's own limit

uint64_t g_base;

bool active(::Ctx* c) {
    return settings::live_bool(settings::Key::FreeCraft) &&
           !(guest::call(c, g_base + layout::kIsOnline, 0) & 1);
}

int hook_count(::Ctx* c, uint64_t, void*) {
    if (!active(c)) return 0;
    c->x[0] = kMost;
    return 1;
}

int hook_execute(::Ctx* c, uint64_t, void*) {
    if (!(c->x[3] & 1) || !active(c)) return 0;
    c->x[3] = 0;
    NXLOG_I("pkp", "free crafting: recipe %u, %u times, no materials taken", static_cast<unsigned>(c->x[1] & 0xffff),
            static_cast<unsigned>(c->x[2]));
    return 0;
}

void install(const FeatureInstall& in) {
    g_base = in.base;
    in.hooks.add_entry(in.base + layout::kCraftableCount, &hook_count);
    in.hooks.add_entry(in.base + layout::kCraftExecute, &hook_execute);
}

}  // namespace

extern const Feature kFreeCraftFeature;
const Feature kFreeCraftFeature = {.name = "free_craft", .install = &install};

}  // namespace nxrt::games::pkp
