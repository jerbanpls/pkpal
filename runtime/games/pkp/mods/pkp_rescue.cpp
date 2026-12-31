// SPDX-License-Identifier: GPL-3.0-or-later
// Go home when stuck (Key::GoHome): L + R + ZL + ZR held for three seconds files the game's own return-home move to the
// town the player is in, as the map's "Which home would you like to return to?" does (kMoveByStage(record, stage, 0, 1, ...)).
// The town is left and loaded again, so an event, a lock or a screen that never ends goes with it.
// Offline only. Never while a town loads: a move filed before the loader has settled stops the game for good (kLoaderSettled).
#include "mods/pkp_rescue.h"

#include "core/pkp_frame_time.h"
#include "core/pkp_guest.h"
#include "core/pkp_layout.h"
#include "core/pkp_settings.h"
#include "nxrt/hooks.h"
#include "nxrt/input_source.h"
#include "nxrt/log.h"

namespace nxrt::games::pkp {
namespace {
using guest::call_n;
using guest::rd;

constexpr const char* kTag = "pkp";
constexpr uint64_t kCombo = (1ull << 6) | (1ull << 7) | (1ull << 8) | (1ull << 9);   // L, R, ZL, ZR; Minus is Save & Quit in the menu
constexpr float kHold = 3.0f;           // seconds
constexpr uint32_t kLoaderQuiet = 30;   // frames: the loader steps once in each while a town loads

struct State {
    uint64_t base = 0;
    FrameTime time;
    float held = 0;   // seconds
    uint32_t tick = 0, loader_seen = 0, loader_state = 0;
    bool loaded = false;
} g;

int hook_loader(::Ctx* c, uint64_t, void*) {
    g.loader_seen = g.tick;
    g.loader_state = rd<uint32_t>(c->x[0] + layout::kStepState);
    g.loaded = true;
    return 0;
}

// Why the move cannot be filed now, or null.
const char* refused(::Ctx* c, uint64_t state) {
    if (!state || !g.loaded) return "no town is loaded";
    if (rd<uint32_t>(state + layout::kTripRecord) < layout::kStageRecordReady) return "a move is under way";
    if (g.loader_state < layout::kLoaderSettled && g.tick - g.loader_seen < kLoaderQuiet) return "a town is loading";
    if (guest::call(c, g.base + layout::kIsOnline, 0) & 1) return "Link Play is open";
    const uint8_t stage = rd<uint8_t>(state + layout::kStateStage);
    if (stage == 0 || stage >= 32 || stage == layout::kStageCloudIsland || stage == layout::kStageDreamIsland) return "not in a town";
    return nullptr;
}

void frame(::Ctx* c) {
    ++g.tick;
    const float before = g.held, passed = g.time.step();
    if ((hid::sampled_buttons() & kCombo) != kCombo || !settings::live_bool(settings::Key::GoHome)) {
        g.held = 0;
        return;
    }
    g.held += passed;
    if (before >= kHold || g.held < kHold) return;   // once per hold
    const uint64_t state = guest::deref(g.base + layout::kGameState);
    if (const char* why = refused(c, state)) {
        NXLOG_I(kTag, "go home: not now: %s (loader %u, %u frames ago)", why, g.loader_state, g.tick - g.loader_seen);
        return;
    }
    const uint8_t stage = rd<uint8_t>(state + layout::kStateStage);
    NXLOG_I(kTag, "go home: town %u again, arriving home", stage);
    call_n<8>(c, g.base + layout::kMoveByStage, {state + layout::kTripRecord, stage, 0, 1, 0, 0, 0, 0});
}

void install(const FeatureInstall& in) {
    g.base = in.base;
    const bool ok = in.hooks.add_entry(g.base + layout::kLoaderStep, &hook_loader) != 0;
    if (!ok) NXLOG_W(kTag, "go home: off, the loader hook was refused");
}
}  // namespace

const Feature kRescueFeature = {.name = "go_home", .install = &install, .game_frame = &frame};
}  // namespace nxrt::games::pkp
