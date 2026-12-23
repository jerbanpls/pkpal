// SPDX-License-Identifier: GPL-3.0-or-later
// World server: the game's own scene events on the server's player (pkp_world_own_scenes.h).
#include "world/server/pkp_world_own_scenes.h"

#include <chrono>

#include "core/pkp_guest.h"
#include "core/pkp_layout.h"
#include "nxrt/log.h"
#include "world/proto/pkp_world_proto.h"
#include "world/server/pkp_world_bodies.h"
#include "world/server/pkp_world_talks.h"

namespace nxrt::games::pkp::world::server::own_scenes {
namespace {

using proto::kTag;
namespace L = layout;

struct Skipped {
    bool on = false, stopped = false;
    uint16_t event = 0;
    uint32_t scene = 0;
    double since = 0;
};
Skipped g_s;   // the game thread only

double now_s() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

bool is_scene(uint32_t s) { return s != L::kNoScene && s >= 1 && s <= L::kSceneIdMax; }

}  // namespace

void game_frame(uint64_t base) {
    const uint64_t r = guest::deref(base + L::kEventRunners);   // lane 0's runner
    if (!guest::ok(r, L::kRunnerSize)) return;
    const uint32_t state = guest::rd<uint32_t>(r + L::kRunnerNow), next = guest::rd<uint32_t>(r + L::kRunnerNext);
    const uint16_t ev = guest::rd<uint16_t>(r + L::kRunnerEvent);
    const uint32_t scene = guest::rd<uint32_t>(r + L::kRunnerScene);
    const bool idle = state >= L::kRunnerIdleFrom && next >= L::kRunnerIdleFrom;
    const double t = now_s();
    if (g_s.on && (idle || ev != g_s.event)) {
        guest::wr<uint16_t>(r + L::kRunnerSkip, guest::rd<uint16_t>(r + L::kRunnerSkip) & ~uint16_t{1});
        NXLOG_I(kTag, "own scenes: event %u (scene %u) on the server's lane 0 ended %.1f s after its skip%s (runner state %u, event now %u)",
                g_s.event, g_s.scene, t - g_s.since, g_s.stopped ? " and the stop" : "", state, ev);
        g_s = {};
    }
    if (idle || !is_scene(scene) || talks::holds_lane0()) return;
    if (!g_s.on) {
        g_s.on = true;
        g_s.event = ev;
        g_s.scene = scene;
        g_s.since = t;
        guest::wr<uint16_t>(r + L::kRunnerSkip, static_cast<uint16_t>(guest::rd<uint16_t>(r + L::kRunnerSkip) | 1));
        NXLOG_I(kTag, "own scenes: event %u plays scene %u on the server's lane 0 (runner state %u; slot 0 %s): nobody watches the server, so the skip "
                "bit is set and its commands finish at once; it must end within %.0f s", ev, scene, state,
                bodies::slot0_seated() ? "SEATED by 4th player" : "idle", kStopSeconds);
        return;
    }
    if (!g_s.stopped && t - g_s.since > kStopSeconds) {
        g_s.stopped = true;
        guest::wr<uint32_t>(r + L::kRunnerNext, L::kRunnerIdleFrom);
        NXLOG_W(kTag, "own scenes: event %u (scene %u) did not end within %.0f s of its skip (runner state %u): its runner is asked to stop "
                "(state asked for set %u)", g_s.event, g_s.scene, kStopSeconds, state, L::kRunnerIdleFrom);
    }
}

}  // namespace nxrt::games::pkp::world::server::own_scenes
