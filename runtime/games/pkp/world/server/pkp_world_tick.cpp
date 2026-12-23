// SPDX-License-Identifier: GPL-3.0-or-later
// World server: the sim tick (pkp_world_tick.h).
#include "world/server/pkp_world_tick.h"

#include <chrono>

#include "nxrt/frame_limiter.h"
#include "nxrt/log.h"
#include "nxrt/play.h"
#include "world/proto/pkp_world_proto.h"

namespace nxrt::games::pkp::world::server::tick {
namespace {

using proto::kTag;
uint64_t g_base = 0;
double g_before = -1;   // the limiter's target before start (restored at stop)
int g_paced = -1;       // -1 not set yet, 0 uncapped, 1 at kTickHz
double g_since = 0;

double now_s() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

void pace(bool up) {
    FrameLimiter* lim = play::limiter();
    if (!lim || g_paced == (up ? 1 : 0)) return;
    const double t = now_s();
    lim->set_target_fps(up ? kTickHz : 0.0);
    NXLOG_I(kTag, "tick: %s -> %s (%.1f s in the previous state; limiter now paces %.1f fps)", g_paced < 0 ? "start" : up ? "loading" : "stage up",
            up ? "stage up: 30 ticks/s" : "uncapped (boot or area load)", g_paced < 0 ? 0.0 : t - g_since, lim->effective_fps());
    g_paced = up ? 1 : 0;
    g_since = t;
}

}  // namespace

void start(uint64_t base) {
    g_base = base;
    g_paced = -1;
    if (FrameLimiter* lim = play::limiter()) g_before = lim->target_fps();
    pace(false);
}

void stop() {
    if (FrameLimiter* lim = play::limiter(); lim && g_before >= 0) lim->set_target_fps(g_before);
    g_base = 0;
    g_before = -1;
}

void game_frame(bool stage_up) {
    if (g_base) pace(stage_up);
}

}  // namespace nxrt::games::pkp::world::server::tick
