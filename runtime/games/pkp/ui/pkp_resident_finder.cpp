// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKP2NX contributors
// Switch-only. Resident Finder (Key::ResidentFinder): the resident of the Pokedex entry opened last gets a picture of twice the size on
// the pause menu's town map. The map's widget draws its residents' pictures anew every frame (0x10788c0); once it is done, ours is
// drawn on top by the game's own call with the game's own picture, so nothing is made or kept. That call also leaves out a place the
// map does not show (0x1164b8c: another floor, or not explored yet). The page and the map are both frames of the game's screens.
#include "ui/pkp_resident_finder.h"

#include <atomic>

#include "core/pkp_guest.h"
#include "core/pkp_layout.h"
#include "core/pkp_settings.h"
#include "nxrt/log.h"
#include "ui/pkp_dex_resident.h"

namespace nxrt::games::pkp::resident_finder {
namespace {
using guest::rd;

constexpr uint64_t kSize = 64ull << 32 | 64;   // the game's own is 32 by 32

enum Found : int { kNothing, kMissing, kIndoors, kHidden, kMarked };
constexpr const char* kTexts[] = {
    nullptr,
    "The resident from the Pokedex entry you opened last is not in this town right now.",
    "The resident from the Pokedex entry you opened last is indoors right now.",
    "The resident from the Pokedex entry you opened last is outdoors, but in a place the map does not show yet.",
    "The resident from the Pokedex entry you opened last has the large picture on the pause menu's map.",
};

uint64_t g_base;
uint16_t g_creature;
bool g_ours, g_drawn;   // our call of kMapFace runs; it got as far as the picture's size
std::atomic<int> g_found{kNothing};

bool on() { return settings::live_bool(settings::Key::ResidentFinder); }

int page_frame(::Ctx* c, uint64_t, void*) {
    const uint16_t creature = on() ? dex_resident::entry_creature(c->x[0]) : 0;
    if (creature && creature != g_creature) {
        g_creature = creature;
        g_found = kNothing;
    }
    return 0;
}

int face_size(::Ctx* c, uint64_t, void*) {
    if (g_ours) c->x[9] = kSize, g_drawn = true;
    return 0;
}

int faces_drawn(::Ctx* c, uint64_t, void*) {
    const uint64_t frame = c->x[29];
    uint8_t stage = 0;
    if (!g_creature || !on() || !rd<uint64_t>(frame - layout::kMapFacesMap)) return 0;
    if (dex_resident::town(c, g_base, &stage) != dex_resident::Town::Ready) return 0;
    int found = kMissing;
    dex_resident::Place at;
    for (uint32_t slot = 0; dex_resident::next(c, g_base, g_creature, &slot, &at);) {
        int now = at.indoors ? kIndoors : kHidden;
        const uint64_t face = at.indoors ? 0 : guest::call(c, g_base + layout::kCreatureFace, g_creature) & 0xffff;
        if (face) {
            const uint64_t pos = reinterpret_cast<uint64_t>(at.pos);
            g_ours = true, g_drawn = false;
            guest::call(c, g_base + layout::kMapFace, frame - layout::kMapFacesArgs, 0, rd<uint64_t>(pos), rd<uint64_t>(pos + 8), face);
            g_ours = false;
            if (g_drawn) now = kMarked;
        }
        if (now > found) found = now;
    }
    if (g_found.exchange(found) != found) NXLOG_I("pkp", "resident finder: creature %u: %s", g_creature, kTexts[found]);
    return 0;
}

void install(const FeatureInstall& in) {
    g_base = in.base;
    if (!in.hooks.add_mid(g_base + layout::kMapFaceSize, &face_size) || !in.hooks.add_mid(g_base + layout::kMapFacesEnd, &faces_drawn) ||
        !in.hooks.add_entry(g_base + layout::kDexPageFrame, &page_frame))
        NXLOG_W("pkp", "resident finder: off, a hook was refused");
}
}  // namespace

const char* status() { return kTexts[g_found.load()]; }

const Feature kResidentFinderFeature = {.name = "resident_finder", .install = &install};
}  // namespace nxrt::games::pkp::resident_finder
