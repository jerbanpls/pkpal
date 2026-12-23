// SPDX-License-Identifier: GPL-3.0-or-later
// World server: a watch on the game's event queue (pkp_world_event_watch.h).
#include "world/server/pkp_world_event_watch.h"

#include <chrono>
#include <map>
#include <utility>

#include "core/pkp_guest.h"
#include "core/pkp_layout.h"
#include "nxrt/log.h"
#include "world/proto/pkp_world_proto.h"
#include "world/server/pkp_world_talk_lanes.h"

namespace nxrt::games::pkp::world::server::event_watch {
namespace {

using proto::kTag;
namespace L = layout;
constexpr unsigned kLanes = 2;

struct Seen {
    double first_s = 0, logged_s = 0;
    uint32_t kind = 0, mode = 0, flags = 0;
    uint16_t scene = 0;
};

uint64_t g_base = 0;
unsigned g_frames = 0;
std::map<std::pair<unsigned, uint16_t>, Seen> g_waiting;   // (lane, record id) -> queued, not started

double now_s() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

void scan() {
    const uint64_t q = guest::deref(g_base + L::kEventQueue), er = guest::deref(g_base + L::kEventRunners);
    if (!q) return;
    const double t = now_s();
    std::map<std::pair<unsigned, uint16_t>, Seen> now;
    for (unsigned lane = 0; lane < kLanes; ++lane) {
        const uint64_t base = q + lane * L::kQueueSlot;
        for (uint32_t i = 0; i < L::kQueueRecords; ++i) {
            const uint64_t node = base + L::kQueueNodes + i * L::kQueueNodeSize;
            const uint64_t rec = guest::rd<uint64_t>(node + L::kQueueNodeRec);
            if (!rec || guest::rd<uint8_t>(node + L::kQueueNodeStarted) || !guest::ok(rec + L::kQueueRecFlags, 4)) continue;
            const uint16_t id = guest::rd<uint16_t>(rec + L::kQueueRecId);
            if (static_cast<uint16_t>(id - 1) >= 0x18ff) continue;
            const auto key = std::make_pair(lane, id);
            const auto it = g_waiting.find(key);
            Seen s = it != g_waiting.end() ? it->second : Seen{t, 0};
            s.kind = guest::rd<uint32_t>(rec + L::kQueueRecKind);
            s.mode = guest::rd<uint32_t>(rec + 0x6ec);
            s.flags = guest::rd<uint32_t>(rec + L::kQueueRecFlags) & 0xffffff;
            s.scene = guest::rd<uint16_t>(rec + L::kQueueRecScene);
            if (t - s.first_s >= kHeldSeconds && t - s.logged_s >= kHeldSeconds) {
                s.logged_s = t;
                const uint64_t r = er ? er + lane * L::kRunnerSize : 0;
                // lane 1 holds whichever talk image the talks module loaded last: a live talk's, the idle one, or a stale one
                NXLOG_I(kTag, "events: lane %u (%s) holds event %u for %.0f s: kind 0x%x, mode %u, flag word 0x%06x, scene %u; %u pending; runner "
                              "state %u (asked %u), its event %u, its scene 0x%x",
                        lane, lane ? talk_lanes::loaded_name() : "the game's lane", id, t - s.first_s, s.kind, s.mode, s.flags, s.scene, guest::rd<uint32_t>(base + L::kQueuePending),
                        r ? guest::rd<uint32_t>(r + L::kRunnerNow) : 0, r ? guest::rd<uint32_t>(r + L::kRunnerNext) : 0,
                        r ? guest::rd<uint16_t>(r + L::kRunnerEvent) : 0, r ? guest::rd<uint32_t>(r + L::kRunnerScene) : 0);
            }
            now[key] = s;
        }
    }
    for (const auto& [k, s] : g_waiting)
        if (!now.count(k) && s.logged_s > 0)
            NXLOG_I(kTag, "events: lane %u event %u (kind 0x%x, scene %u) started or left after %.0f s", k.first, k.second, s.kind, s.scene,
                    t - s.first_s);
    g_waiting.swap(now);
}

}  // namespace

void start(uint64_t base) {
    g_base = base;
    g_frames = 0;
    g_waiting.clear();
    NXLOG_I(kTag, "events: watch up (both lanes read every %u frames; a record not started after %.0f s is logged)", kScanFrames, kHeldSeconds);
}

void stop() { g_base = 0; }

void game_frame(::Ctx* c, bool stage_up) {
    (void)c;
    if (!g_base) return;
    if (!stage_up) {
        g_waiting.clear();
        return;
    }
    if (++g_frames % kScanFrames == 0) scan();
}

}  // namespace nxrt::games::pkp::world::server::event_watch
