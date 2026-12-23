// SPDX-License-Identifier: GPL-3.0-or-later
// World server: the world-state domains' writers, logged (pkp_world_domain_writers.h).
#include "world/server/pkp_world_domain_writers.h"

#include <cstdint>

#include "core/pkp_guest.h"
#include "core/pkp_layout.h"
#include "nxrt/log.h"
#include "world/proto/pkp_world_proto.h"
#include "world/shared/pkp_world_domains.h"

namespace nxrt::games::pkp::world::server::domain_writers {
namespace {

using proto::kTag;
namespace L = layout;

uint64_t g_base = 0;
domains::Ticker g_ticker("server");
uint64_t g_recompute = 0, g_batch = 0, g_homes = 0, g_detects = 0, g_found = 0, g_scenes = 0, g_dex = 0, g_dex_scenes = 0, g_recipes = 0;

bool due(uint64_t n) { return n <= kLogFirst || n % kLogEvery == 0; }
uint64_t root() { return guest::deref(g_base + L::kSaveRoot); }
unsigned long long from(::Ctx* c) { return static_cast<unsigned long long>(c->x[30] - g_base); }

int on_recompute(::Ctx* c, uint64_t, void*) {
    if (due(++g_recompute))
        NXLOG_I(kTag, "domains: habitat / home recompute runs (from 0x%llx; run %llu, population batches so far %llu)", from(c),
                static_cast<unsigned long long>(g_recompute), static_cast<unsigned long long>(g_batch));
    return 0;
}

int on_batch(::Ctx*, uint64_t, void*) {
    ++g_batch;
    return 0;
}

int on_home(::Ctx* c, uint64_t, void*) {
    if (!due(++g_homes)) return 0;
    const uint32_t chara = static_cast<uint32_t>(c->x[0]);
    const uint64_t r = root();
    unsigned type = 0, house = 0, stage = 0;
    if (r && chara < L::kHomeCount) {
        const uint64_t rec = r + L::kSaveHome + uint64_t{chara} * L::kHomeSize;
        type = guest::rd<uint8_t>(rec + L::kHomeKind);
        house = guest::rd<uint16_t>(rec + L::kHomeHouse);
        stage = guest::rd<uint8_t>(rec + L::kHomeStage);
    }
    NXLOG_I(kTag, "domains: home of creature %u set: type %u, house %u, stage %u (was type %u, house %u, stage %u; from 0x%llx; write %llu)",
            chara, static_cast<unsigned>(c->x[1] & 0xff), static_cast<unsigned>(c->x[2] & 0xffff), static_cast<unsigned>(c->x[3] & 0xff), type,
            house, stage, from(c), static_cast<unsigned long long>(g_homes));
    return 0;
}

int on_detect(::Ctx* c, uint64_t, void*) {
    if (due(++g_detects))
        NXLOG_I(kTag, "domains: placed habitat %u detected (w1 %u; from 0x%llx; detection %llu)", static_cast<unsigned>(c->x[2] & 0xffff),
                static_cast<unsigned>(c->x[1] & 0xffff), from(c), static_cast<unsigned long long>(g_detects));
    return 0;
}

int on_found(::Ctx* c, uint64_t, void*) {
    if (!due(++g_found)) return 0;
    const uint32_t hab = static_cast<uint32_t>(c->x[0] & 0xffff);
    const uint64_t r = root();
    const int was = r && hab < L::kHabitatMax ? guest::rd<uint8_t>(r + L::kHabitatHistory + uint64_t{hab} * L::kHabitatHistorySize) : -1;
    NXLOG_I(kTag, "domains: habitat %u found (%s, history byte 0x%x; from 0x%llx; find %llu)", hab, was >= 0 && (was & 1) ? "known" : "new",
            was, from(c), static_cast<unsigned long long>(g_found));
    return 0;
}

int on_habitat_scene(::Ctx* c, uint64_t, void*) {
    if (due(++g_scenes))
        NXLOG_I(kTag, "domains: \"new habitat\" scene queued on the server (slot %u, habitat %u, placed %u, flag %u; from 0x%llx): no client "
                      "plays it (the found bits reach them as field deltas)",
                static_cast<unsigned>(c->x[0] & 0xff), static_cast<unsigned>(c->x[1] & 0xffff), static_cast<unsigned>(c->x[2] & 0xffff),
                static_cast<unsigned>(c->x[3] & 0xff), from(c));
    return 0;
}

int on_dex(::Ctx* c, uint64_t, void* user) {
    if (due(++g_dex))
        NXLOG_I(kTag, "domains: dex bit %u of creature %u set (from 0x%llx; dex write %llu)", static_cast<unsigned>(reinterpret_cast<uintptr_t>(user)),
                static_cast<unsigned>(c->x[0] & 0xffff), from(c), static_cast<unsigned long long>(g_dex));
    return 0;
}

int on_dex_scene(::Ctx* c, uint64_t, void*) {
    const uint16_t actor = guest::ok(c->x[1], 2) ? guest::rd<uint16_t>(c->x[1]) : 0;
    if (due(++g_dex_scenes))
        NXLOG_I(kTag, "domains: \"registered\" scene queued on the server (slot %u, actor 0x%x; from 0x%llx): no client plays it",
                static_cast<unsigned>(c->x[0] & 0xff), actor, from(c));
    return 0;
}

int on_recipe(::Ctx* c, uint64_t, void*) {
    if (!due(++g_recipes)) return 0;
    const uint32_t id = static_cast<uint32_t>(c->x[1] & 0xffff);
    const uint64_t r = root();
    const int flags = r && id <= L::kRecipeMax ? guest::rd<uint8_t>(r + L::kSaveRecipes + uint64_t{id} * L::kRecipeSize + L::kRecipeFlags) : -1;
    NXLOG_I(kTag, "domains: recipe %u learn (%s, quiet %u; player 0x%llx; from 0x%llx; learn %llu)", id,
            flags < 0 ? "id out of range" : (flags & L::kRecipeKnown) ? "known already" : "new", static_cast<unsigned>(c->x[2] & 0xff),
            static_cast<unsigned long long>(c->x[0]), from(c), static_cast<unsigned long long>(g_recipes));
    return 0;
}

}  // namespace

void install(HookSet& hooks, uint64_t base) {
    g_base = base;
    g_ticker.reset();
    g_recompute = g_batch = g_homes = g_detects = g_found = g_scenes = g_dex = g_dex_scenes = g_recipes = 0;
    hooks.add_entry(base + L::kHabitatRecompute, &on_recompute);
    hooks.add_entry(base + L::kPopulationBatch, &on_batch);
    hooks.add_entry(base + L::kHomeWrite, &on_home);
    hooks.add_entry(base + L::kHabitatDetect, &on_detect);
    hooks.add_entry(base + L::kHabitatFound, &on_found);
    hooks.add_entry(base + L::kHabitatScene, &on_habitat_scene);
    for (uintptr_t i = 0; i < std::size(L::kDexSetters); ++i) hooks.add_entry(base + L::kDexSetters[i], &on_dex, reinterpret_cast<void*>(i));
    hooks.add_entry(base + L::kDexScene, &on_dex_scene);
    hooks.add_entry(base + L::kRecipeLearn, &on_recipe);
    NXLOG_I(kTag, "domains: log hooks on the habitat recompute, population batch, home writer, habitat detection / find / scene, the dex "
                  "setters and scene and the recipe learn; %zu world domains digested",
            std::size(L::kWorldDomains));
}

void stop() {
    if (!g_base) return;
    g_ticker.tick(root(), 0, "stop");
    NXLOG_I(kTag, "domains: stop: %llu habitat recomputes, %llu population batches, %llu home writes, %llu detections, %llu finds, %llu "
                  "habitat scenes, %llu dex writes, %llu dex scenes, %llu recipe learns",
            static_cast<unsigned long long>(g_recompute), static_cast<unsigned long long>(g_batch), static_cast<unsigned long long>(g_homes),
            static_cast<unsigned long long>(g_detects), static_cast<unsigned long long>(g_found), static_cast<unsigned long long>(g_scenes),
            static_cast<unsigned long long>(g_dex), static_cast<unsigned long long>(g_dex_scenes), static_cast<unsigned long long>(g_recipes));
    g_base = 0;
}

void game_frame(bool stage_up, double now_s) {
    if (!g_base || !stage_up) return;
    g_ticker.tick(root(), now_s);
}

}  // namespace nxrt::games::pkp::world::server::domain_writers
