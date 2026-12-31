// SPDX-License-Identifier: GPL-3.0-or-later
// Finish Crafting Now (a button of the Cheats tab). Modelled on pkp_skip_build.cpp.
//
// What it relies on (core/pkp_layout.h "m_CraftRefine"): the character's item-making job record, **(main + kSaveRoot) + kCraftWorkOwn +
// chara * kCraftWorkSize (kCharaCount records, 0x40 bytes): +0x18 f32 seconds left (only the host ticks it, 0x3b38f0), +0x1c u16 recipe
// (1..kRecipeMax), +0x22 u8 finished. A job in progress has a valid recipe, is not finished and has time left. Its timer is set to a
// tiny positive value, so the game's own tick (0x3b38f0) runs the finishing steps on the next frame. Nothing else is written: not the
// made / taken counts, not the end flag, no game function is called.
// Own records only (never the visitor's copy kCraftWorkHostCopy; Cloud Island's third set is left alone). Host or offline only.
// Not measured: the root being **(main + kSaveRoot) for these offsets is read from the notes, not measured here.
#include "mods/pkp_finish_craft.h"

#include "core/pkp_guest.h"
#include "core/pkp_layout.h"
#include "nxrt/log.h"

namespace nxrt::games::pkp::finish_craft {
namespace {

constexpr const char* kTag = "pkp";
constexpr float kTiny = 0.001f;        // seconds left after the speed-up (the tick takes it from there)
constexpr float kMaxLeft = 7 * 86400.0f;  // a timer above a week is not a timer: left alone

using guest::ok;
using guest::rd;

uint64_t g_base = 0;

void install(const FeatureInstall& in) { g_base = in.base; }

}  // namespace

bool finish_all(::Ctx* c) {
    if (!g_base || !c) return false;
    if ((guest::call(c, g_base + layout::kIsOnline, 0) & 1) && !(guest::call(c, g_base + layout::kIsHost, 0) & 1)) {
        NXLOG_I(kTag, "finish crafting: refused, Link Play and this player is not the host");
        return false;
    }
    const uint64_t root = guest::deref(g_base + layout::kSaveRoot);
    const uint64_t recs = root + layout::kCraftWorkOwn;
    if (!root || !ok(recs, layout::kCharaCount * layout::kCraftWorkSize)) {
        NXLOG_I(kTag, "finish crafting: no save loaded, nothing changed");
        return false;
    }
    int sped = 0, idle = 0, ended = 0, odd = 0;
    for (uint32_t chara = 0; chara < layout::kCharaCount; ++chara) {
        const uint64_t rec = recs + chara * layout::kCraftWorkSize;
        const uint16_t recipe = rd<uint16_t>(rec + layout::kCraftWorkRecipe);
        if (recipe < 1 || recipe > layout::kRecipeMax) { ++idle; continue; }
        if (rd<uint8_t>(rec + layout::kCraftWorkEnd)) { ++ended; continue; }
        const float left = rd<float>(rec + layout::kCraftWorkTimer);
        if (!(left > 0.0f)) { ++idle; continue; }   // no time left (or NaN): the tick has it
        if (left > kMaxLeft) { ++odd; continue; }
        if (left > kTiny) {
            guest::wr<float>(rec + layout::kCraftWorkTimer, kTiny);
            ++sped;
            if (sped <= 8)
                NXLOG_I(kTag, "finish crafting: chara %u recipe %u, %d s left -> done on the next tick", chara, recipe, static_cast<int>(left));
        }
    }
    NXLOG_I(kTag, "finish crafting: %d jobs sped up, %d already ended, %d without a job or time, %d not read", sped, ended, idle, odd);
    return sped > 0;
}

extern const Feature kFinishCraftFeature;
const Feature kFinishCraftFeature = {.name = "finish_craft", .install = &install};

}  // namespace nxrt::games::pkp::finish_craft
