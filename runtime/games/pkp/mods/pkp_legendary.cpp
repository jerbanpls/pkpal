// SPDX-License-Identifier: GPL-3.0-or-later
// Switch-only. Legendary Tracker. No hook: the Settings screen asks status() for the row's description.
//
// How the game decides it (main 3.0.0):
//  * The island's theme is the doll the player gives Drifloon, so it is chosen at the visit and not by the day.
//  * Then, before anything else (0x4f2df4 -> 0xa68254), one draw of 0..99 is made from the island seed (0x16bbc4, both of its terms are
//    the seed). At or below the doll's chance the island gets a rare spot (flag at kDreamGenThemed). Only that spot can hold a
//    legendary: 0xa6f310 skips residents with flag bit 1 everywhere else. Who comes to the spot is drawn later, on the finished
//    terrain, among the legendary and ordinary residents. So "none" is certain, and "can appear" is a chance.
//  * The seed is time and random bits, made again whenever a town loads (0xbb188, 0xa64bc8). In between only the trip itself writes it
//    (0x2473ac, 0x2473f4), after the draw. So the answer holds until the player changes towns or restarts.
//  * Ditto and substitute dolls pick a theme by themselves (0xa687d8) with a chance of their own; nothing is said about them.
#include "mods/pkp_legendary.h"

#include <bit>

#include "core/pkp_guest.h"
#include "core/pkp_layout.h"
#include "nxrt/log.h"
#include "ui/pkp_options_model.h"

namespace nxrt::games::pkp::legendary {
namespace {

using options_detail::put_str;

// By island number, the row the save keeps for today (layout::kDreamToday). 6 and 7 are the Ditto and substitute dolls: the game
// saves the island they turned into.
struct Island { uint16_t doll; uint8_t chance; const char* name; const char* legendary; };
constexpr Island kIslands[] = {
    {}, {0x61d, 55, "Eevee", "Suicune"}, {0x699, 65, "Arcanine", "Entei"}, {0x4f6, 55, "Clefairy", nullptr},
    {0x61c, 55, "Pikachu", "Raikou"}, {0x692, 55, "Dragonite", "Mewtwo"}, {}, {}, {0x21c, 62, "Starmie", "Phione"},
    {0x9c1, 63, "Butterfree", "Cresselia"},
};

uint64_t g_base;
char g_text[256];
uint32_t g_logged_seed;

// 0x16bbc4 with x1 = 100 and *x2 = the seed.
uint32_t draw(uint32_t seed) {
    constexpr uint32_t kMix = 0x9e3779b9;
    const uint32_t a = (seed * 2 ^ 0x00bc602f) * kMix;
    const uint32_t b = (std::rotl(a, 6) ^ a) * kMix;
    return ((b << 5 ^ b >> 12) + b) % 100;
}

const char* today(const Island& island, uint64_t gen) {
    if (!island.name) return nullptr;
    char* const end = g_text + sizeof g_text;
    char* o = put_str(g_text, end, "Today's island: ");
    o = put_str(o, end, island.name);
    if (!island.legendary) {
        put_str(o, end, " doll. No legendary comes to this one.");
        return g_text;
    }
    o = put_str(o, end, " doll. ");
    // The draw stays in memory until the next trip; after a restart the doll there is 0.
    if (guest::rd<uint16_t>(gen + layout::kDreamGenTheme) != island.doll) {
        o = put_str(o, end, island.legendary);
        put_str(o, end, " comes to it on some trips.");
    } else if (guest::rd<uint8_t>(gen + layout::kDreamGenThemed)) {
        o = put_str(o, end, island.legendary);
        put_str(o, end, " can appear there.");
    } else {
        put_str(o, end, "No legendary there this time.");
    }
    return g_text;
}

const char* next_trip(uint32_t seed) {
    const uint32_t drawn = draw(seed);
    char* const end = g_text + sizeof g_text;
    char* o = put_str(g_text, end, "Can appear next trip, by doll: ");
    bool any = false;
    for (const Island& island : kIslands) {
        if (!island.legendary || drawn > island.chance) continue;   // 0xa6841c: cset ls
        if (any) o = put_str(o, end, ", ");
        any = true;
        o = put_str(o, end, island.legendary);
        o = put_str(o, end, " (");
        o = put_str(o, end, island.name);
        o = put_str(o, end, ")");
    }
    if (any) put_str(o, end, ".");
    else put_str(g_text, end, "Next trip: no legendary. Change towns for a new chance. (Ditto and substitute dolls are not checked.)");
    if (seed != g_logged_seed) NXLOG_I("legendary", "seed 0x%08x, draw %u of 100: %s", seed, drawn, g_text);
    g_logged_seed = seed;
    return g_text;
}

void install(const FeatureInstall& in) { g_base = in.base; }

}  // namespace

const char* status() {
    const uint64_t state = guest::deref(g_base + layout::kGameState), save = guest::deref(g_base + layout::kSaveRoot);
    if (!state || !save) return nullptr;
    const uint8_t stage = guest::rd<uint8_t>(state + layout::kStateStage);
    if ((guest::rd<uint8_t>(state + layout::kStateSession) & layout::kSessionOnline) || stage == layout::kStageCloudIsland) return nullptr;
    if (!(guest::rd<uint8_t>(state + layout::kStateDreams) & layout::kDreamsRun)) return nullptr;
    const uint64_t gen = guest::deref(state + layout::kDreamGenObj);   // 0xa6827c: one load from the game state
    uint32_t seed = 0;
    if (!gen || !guest::read(gen + layout::kDreamGenSeed, seed) || !seed) return nullptr;
    if (guest::rd<uint8_t>(save + layout::kDreamUsed) & layout::kDreamUsedToday) {
        const uint8_t n = guest::rd<uint8_t>(save + layout::kDreamToday);
        return n < sizeof kIslands / sizeof kIslands[0] ? today(kIslands[n], gen) : nullptr;
    }
    return stage == layout::kStageDreamOffline ? nullptr : next_trip(seed);
}

const Feature kLegendaryFeature = {.name = "legendary", .install = &install};

}  // namespace nxrt::games::pkp::legendary
