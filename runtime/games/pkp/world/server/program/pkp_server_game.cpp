// SPDX-License-Identifier: GPL-3.0-or-later
// Game layer for recompia-server: headless dedicated world server. Registers only save_uuid, job_spin, and kServerFeature.
#include "core/pkp_game.h"
#include "core/pkp_feature.h"
#include "core/pkp_job_spin.h"
#include "core/pkp_layout.h"
#include "core/pkp_save_uuid.h"
#include "world/server/program/pkp_server_feature.h"
#if NXRT_TESTTOOLS
#include "test/pkp_test_bridge.h"
#include "test/pkp_test_bridge_probes.h"
#include "world/server/pkp_world_actions.h"
#include "world/server/pkp_world_weather.h"
#endif

#include <array>
#include <cstring>
#include <iterator>

#include "play_game.h"
#include "play_types.h"

namespace nxrt::games::pkp {
namespace {

constexpr const Feature* kFeatures[] = {
    &kSaveUuidFeature,
    &kJobSpinFeature,
    &kServerFeature,
#if NXRT_TESTTOOLS
    &kTestBridgeFeature,
#endif
};
constexpr size_t kFeatureCount = std::size(kFeatures);

struct Registry {
    HookSet sets[kFeatureCount];
    HookSet tick;
    bool installed = false;
};

Registry& reg() {
    static Registry r;
    return r;
}

int hook_game_frame(::Ctx* c, uint64_t, void*) {
    for (const Feature* f : kFeatures)
        if (f->game_frame) f->game_frame(c);
    return 0;
}

void install_all(uint64_t base, play::GameHost* host, const play::Settings& s) {
    Registry& r = reg();
    if (r.installed) return;
#if NXRT_TESTTOOLS
    test_bridge::Role br;
    br.name = "world_server";
    br.has_renderer = false;
    br.allow_world_mut = true;
    br.status = [](::Ctx* c, uint64_t b, uint64_t frame, std::string* out) {
        *out = "{\"bridge_role\":\"world_server\",\"players\":" + std::to_string(server_player_count()) +
               ",\"stage_up\":" + test_bridge::b2s(test_bridge::stage_is_up(b)) +
               ",\"area\":" + std::to_string(test_bridge::current_area(b)) +
               ",\"title_name_missing\":" + test_bridge::b2s(test_bridge::title_name_missing(c, b)) +
               ",\"frame\":" + std::to_string(frame) + "}";
        return true;
    };
    br.server_tp = [](unsigned slot, const float pos[3], float yaw, std::string* out_msg) {
        *out_msg = server_queue_tp(slot, pos, yaw);
        return true;
    };
    br.server_weather = [](unsigned id, bool lock, std::string* out_msg) {
        *out_msg = world::server::weather::set(id, lock);
        return true;
    };
    br.server_give = [](unsigned slot, uint32_t item, uint8_t count, std::string* out_msg) {
        world::server::actions::give(slot, item, count);
        *out_msg = "queued";
        return true;
    };
    test_bridge::set_role(br);
#endif
    r.tick.add_mid(base + layout::kFrameStep, &hook_game_frame);
    for (size_t i = 0; i < kFeatureCount; ++i)
        if (kFeatures[i]->install) kFeatures[i]->install(FeatureInstall{base, host, s, r.sets[i]});
    r.installed = true;
}

void frame_all(bool in_game, double step_seconds, play::GameFrame* out) {
    for (const Feature* f : kFeatures)
        if (f->frame) f->frame(in_game, step_seconds, out);
}

void remove_all() {
    Registry& r = reg();
    r.tick.clear();
    for (size_t i = kFeatureCount; i-- > 0;) {
        r.sets[i].clear();
        if (kFeatures[i]->remove) kFeatures[i]->remove();
    }
    r.installed = false;
}

const play::GamePlay& game_play() {
    static const play::GamePlay t = [] {
        play::GamePlay p;
        p.frame_update = layout::kFrameUpdate;
        p.install = &install_all;
        p.remove = &remove_all;
        p.frame = &frame_all;
        return p;
    }();
    return t;
}

}  // namespace

const game::Info& full_info() {
    static const game::Info info = [] {
        game::Info g = core_info();
        g.play = &game_play();
        return g;
    }();
    return info;
}

}  // namespace nxrt::games::pkp

void nxrt_register_game_pkp() { nxrt::game::set_current(&nxrt::games::pkp::full_info()); }
