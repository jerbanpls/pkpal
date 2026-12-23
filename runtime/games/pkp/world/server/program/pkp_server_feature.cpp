// SPDX-License-Identifier: GPL-3.0-or-later
// Dedicated world server feature (pkp_server_feature.h).
#include "world/server/program/pkp_server_feature.h"

#include <atomic>
#include <chrono>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "core/pkp_hook_set.h"
#include "core/pkp_settings.h"
#include "nxrt/log.h"
#include "nxrt/play.h"
#include "world/proto/pkp_world_proto.h"
#include "world/server/pkp_world_acting.h"
#include "world/server/pkp_world_actions.h"
#include "world/server/pkp_world_bodies.h"
#include "world/server/pkp_world_building.h"
#include "world/server/pkp_world_console.h"
#include "world/server/pkp_world_dirty.h"
#include "world/server/pkp_world_domain_writers.h"
#include "world/server/pkp_world_entities.h"
#include "world/server/pkp_world_event_watch.h"
#include "world/server/pkp_world_executor.h"
#include "world/server/pkp_world_followers.h"
#include "world/server/pkp_world_friends.h"
#include "world/server/pkp_world_import.h"
#include "world/server/pkp_world_mode_stack.h"
#include "world/server/pkp_world_moments.h"
#include "world/server/pkp_world_own_scenes.h"
#include "world/server/pkp_world_passcode.h"
#include "world/server/pkp_world_pause.h"
#include "world/server/pkp_world_photo.h"
#include "world/server/pkp_world_player_data.h"
#include "world/server/pkp_world_regions.h"
#include "world/server/pkp_world_requests.h"
#include "world/server/pkp_world_server.h"
#include "world/server/pkp_world_server_config.h"
#include "world/server/pkp_world_snapshot.h"
#include "world/server/pkp_world_talks.h"
#include "world/server/pkp_world_tick.h"
#include "world/server/pkp_world_travel.h"
#include "world/server/pkp_world_weather.h"
#include "world/shared/pkp_world_players.h"
#include "world/shared/pkp_world_title.h"

namespace nxrt::games::pkp {
namespace {

using world::proto::kTag;

#if NXRT_TESTTOOLS
struct PendingTp {
    unsigned slot = 0;
    float pos[3] = {};
    float heading = 0;
};
#endif

struct State {
    uint64_t base = 0;
    std::unique_ptr<world::server::Server> server;
    std::unique_ptr<world::server::Console> console;
    std::atomic<uint64_t> ticks{0};
#if NXRT_TESTTOOLS
    std::atomic<int> player_count{0};
    std::mutex tp_mu;
    std::vector<PendingTp> pending_tp;
#endif
    bool stopping = false;
    bool quit_asked = false;
};

State& st() {
    static State s;
    return s;
}

double now_s() {
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

void install(const FeatureInstall& in) {
    State& s = st();
    s.base = in.base;
    const world::server::server_config::Values scfg = world::server::server_config::load();
    world::server::Config c;
    c.port = static_cast<uint16_t>(settings::get_int(settings::Key::WorldPort));
    c.max_players = static_cast<int>(settings::get_int(settings::Key::WorldMaxPlayers));
    c.password = settings::get_str(settings::Key::WorldPassword);
    c.autosave_minutes = static_cast<int>(settings::get_int(settings::Key::WorldAutosaveMinutes));
    c.backup_every = static_cast<int>(settings::get_int(settings::Key::WorldBackupEvery));
    c.backups_kept = static_cast<int>(settings::get_int(settings::Key::WorldBackupsKept));
    c.relay_address = settings::get_str(settings::Key::WorldRelay);
    c.server_id = settings::get_str(settings::Key::WorldServerId);
    NXLOG_I(kTag, "recompia-server: starting '%s'", scfg.world_name.c_str());
    auto srv = std::make_unique<world::server::Server>();
    std::string err;
    if (!srv->start(c, in.base, &err)) {
        NXLOG_E(kTag, "recompia-server: cannot start: %s; quitting", err.c_str());
        play::request_quit("recompia-server: server failed to start");
        return;
    }
    s.server = std::move(srv);
    s.console = std::make_unique<world::server::Console>();
    world::server::snapshot::start(in.base);
    world::server::world_import::start(in.base, settings::get_str(settings::Key::WorldImportUuid));
    world::server::bodies::start(in.base);
    world::server::entities::start(in.base);
    world::server::tick::start(in.base);
    world::server::pause::install(in.hooks, in.base, settings::get_bool(settings::Key::WorldPauseWhenEmpty));
    world::server::actions::start(in.base);
    world::server::executor::start(in.base);
    world::server::acting::install(in.hooks, in.base);
    world::server::building::start(in.base);
    world::server::photo::start(in.base);
    world::server::regions::start(in.base);
    world::server::requests::install(in.hooks, in.base);
    world::server::dirty::install(in.hooks, in.base);
    world::server::talks::install(in.hooks, in.base);
    world::server::moments::install(in.hooks, in.base);
    world::server::friends::install(in.hooks, in.base);
    world::server::followers::install(in.hooks, in.base);
    world::server::passcode::install(in.hooks, in.base);
    world::server::event_watch::start(in.base);
    world::server::travel::install(in.hooks, in.base);
    world::server::domain_writers::install(in.hooks, in.base);
    world::server::weather::start(in.base);
    world::title::install(in.hooks, in.base, "server");
}

void frame(bool, double, play::GameFrame*) {
    State& s = st();
    if (!s.server) return;
    s.server->frame(now_s(), s.ticks.load(std::memory_order_relaxed));
    const int pcount = s.server->players();
#if NXRT_TESTTOOLS
    s.player_count.store(pcount, std::memory_order_relaxed);
    {
        std::vector<PendingTp> tps;
        {
            std::lock_guard<std::mutex> lk(s.tp_mu);
            tps.swap(s.pending_tp);
        }
        for (const PendingTp& tp : tps) {
            const std::string r = s.server->place_player(tp.slot, tp.pos, tp.heading);
            NXLOG_I(kTag, "recompia-server: bridge tp slot %u -> %s", tp.slot, r.c_str());
        }
    }
#endif
    world::server::pause::set_players(pcount);
    if (s.console && !s.stopping && s.console->frame(*s.server)) {
        s.stopping = true;
        s.server->begin_stop();
    }
    if (s.stopping && !s.quit_asked && s.server->stop_ready()) {
        s.quit_asked = true;
        s.server->stop(world::proto::kByeServerStopping, "the server is stopping");
        play::request_quit("recompia-server: stop from the console");
    }
}

void game_frame(::Ctx* c) {
    State& s = st();
    const uint64_t tick = s.ticks.fetch_add(1, std::memory_order_relaxed) + 1;
    if (!s.base || !s.server) return;
    const bool up = world::players::world_up(s.base);
    world::server::bodies::game_frame(c, up);
    world::server::entities::game_frame(c, up);
    world::server::tick::game_frame(up);
    world::server::pause::game_frame(up);
    world::server::actions::game_frame(c, up);
    world::server::executor::game_frame(c, up);
    world::server::photo::game_frame(c, up);
    world::server::talks::game_frame(c, up);
    world::server::own_scenes::game_frame(s.base);
    world::server::dirty::game_frame(c, up);
    world::server::regions::game_frame(up);
    world::server::requests::game_frame(up);
    world::server::building::game_frame(up);
    world::server::followers::game_frame(c, up);
    world::server::passcode::game_frame(c, up);
    world::server::event_watch::game_frame(c, up);
    world::server::weather::game_frame(c, up);
    world::server::domain_writers::game_frame(up, now_s());
    world::server::player_data::game_frame(now_s());
    world::server::world_import::game_frame(up, now_s());
    world::server::travel::game_frame(c, up);
    world::server::mode_stack::game_frame(s.base);
    world::server::snapshot::game_frame(c, tick);
}

void remove() {
    State& s = st();
    if (s.server) {
        s.server->stop(world::proto::kByeServerStopping, "the server is stopping");
        world::server::snapshot::stop();
        world::server::world_import::stop();
        world::server::bodies::stop();
        world::server::entities::stop();
        world::server::tick::stop();
        world::server::pause::stop();
        world::server::talks::stop();
        world::server::moments::stop();
        world::server::actions::stop();
        world::server::executor::stop();
        world::server::acting::stop();
        world::server::building::stop();
        world::server::followers::stop();
        world::server::passcode::stop();
        world::server::event_watch::stop();
        world::server::photo::stop();
        world::server::dirty::stop();
        world::server::regions::stop();
        world::server::requests::stop();
        world::server::travel::stop();
        world::server::domain_writers::stop();
        world::server::weather::stop();
        world::server::player_data::flush(0, true, "server stop");
        world::title::reset();
    }
    s.console.reset();
    s.server.reset();
    s.base = 0;
    s.stopping = s.quit_asked = false;
}

}  // namespace

const Feature kServerFeature = {
    .name = "recompia_server",
    .install = &install,
    .remove = &remove,
    .frame = &frame,
    .game_frame = &game_frame,
};

#if NXRT_TESTTOOLS
int server_player_count() { return st().player_count.load(std::memory_order_relaxed); }

std::string server_queue_tp(unsigned slot, const float pos[3], float heading) {
    State& s = st();
    std::lock_guard<std::mutex> lk(s.tp_mu);
    s.pending_tp.push_back({slot, {pos[0], pos[1], pos[2]}, heading});
    return "queued tp for slot " + std::to_string(slot);
}
#endif

}  // namespace nxrt::games::pkp
