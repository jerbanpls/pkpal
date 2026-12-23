// SPDX-License-Identifier: GPL-3.0-or-later
// Clean-room terminal client feature (pkp_terminal_feature.h).
#include "world/terminal/pkp_terminal_feature.h"

#include <atomic>
#include <chrono>
#include <memory>
#include <string>
#include <vector>

#include "core/pkp_hook_set.h"
#include "core/pkp_settings.h"
#include "nxrt/config.h"
#include "nxrt/log.h"
#include "nxrt/play.h"
#include "nxrt/services_api.h"
#include "world/client/pkp_world_apply.h"
#include "world/client/pkp_world_moments.h"
#include "world/client/pkp_world_own_player.h"
#include "world/client/pkp_world_replica.h"
#include "world/client/pkp_world_shared.h"
#include "world/proto/pkp_world_proto.h"
#include "world/shared/pkp_world_players.h"
#include "world/shared/pkp_world_title.h"
#include "world/shared/pkp_world_trip.h"
#include "world/terminal/pkp_terminal_client.h"
#include "world/terminal/pkp_terminal_frame.h"
#include "world/terminal/pkp_terminal_hud.h"
#include "world/terminal/pkp_terminal_input.h"
#include "world/terminal/pkp_terminal_talk.h"
#include "world/terminal/pkp_terminal_talk_remote.h"
#include "world/terminal/pkp_terminal_travel.h"
#include "world/terminal/pkp_terminal_wall.h"

namespace nxrt::games::pkp {
namespace {

namespace fsapi = nxrt::services::fsapi;
namespace wc = nxrt::games::pkp::world::client;
using world::proto::kTag;

constexpr double kSnapshotWaitSeconds = 180.0;
constexpr const char* kKeptLocal = "/S00";
constexpr const char* kKeptAlbum = "/G00/SCSHDAT.BIN";

struct State {
    uint64_t base = 0;
    std::unique_ptr<world::terminal::TerminalClient> client;
    std::atomic<world::terminal::TerminalClient*> client_ptr{nullptr};
};

State& st() {
    static State s;
    return s;
}

double now_s() {
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

bool provide_save(const std::string& key, std::vector<fsapi::SaveImageFile>* files, std::string* why) {
    world::terminal::TerminalClient* c = st().client_ptr.load(std::memory_order_acquire);
    if (!c) {
        *why = "terminal client is gone";
        return false;
    }
    NXLOG_I(kTag, "terminal: save %s mounted from server snapshot", key.c_str());
    world::proto::Snapshot s;
    if (!c->await_snapshot(kSnapshotWaitSeconds, &s, why)) {
        NXLOG_E(kTag, "terminal: no snapshot (%s); quitting", why->c_str());
        play::request_quit("recompia-world: no snapshot from server");
        return false;
    }
    for (world::proto::SnapshotFile& f : s.files) files->push_back({std::move(f.path), std::move(f.bytes)});
    return true;
}

void install(const FeatureInstall& in) {
    State& s = st();
    s.base = in.base;
    world::terminal::Config c;
    c.address = settings::get_str(settings::Key::WorldConnect);
    c.default_port = static_cast<uint16_t>(settings::get_int(settings::Key::WorldPort));
    c.password = settings::get_str(settings::Key::WorldPassword);
    c.relay_address = settings::get_str(settings::Key::WorldRelay);
    c.server_id = settings::get_str(settings::Key::WorldServerId);
    NXLOG_I(kTag, "recompia-world: connecting to '%s' (clean-room terminal client; only %s and %s stay local)",
            c.address.c_str(), kKeptLocal, kKeptAlbum);
    s.client = std::make_unique<world::terminal::TerminalClient>(c, in.base);
    s.client_ptr.store(s.client.get(), std::memory_order_release);
    fsapi::set_save_image_provider(&provide_save, {kKeptLocal, kKeptAlbum});
    world::title::install(in.hooks, in.base, "client");
    world::terminal::frame::install(in.hooks, in.base);
#ifdef PKP_RELEASE
    const char* default_wall = "detect";
    world::terminal::wall::Mode wmode = world::terminal::wall::Mode::DetectLog;
#else
    const char* default_wall = "hard";
    world::terminal::wall::Mode wmode = world::terminal::wall::Mode::HardFail;
#endif
    const std::string wm = nxrt::config_get_str("world", "wall", default_wall);
    if (wm == "hard") wmode = world::terminal::wall::Mode::HardFail;
    else if (wm == "census") wmode = world::terminal::wall::Mode::Census;
    else if (wm == "detect") wmode = world::terminal::wall::Mode::DetectLog;
    world::terminal::wall::install(in.hooks, in.base, wmode);
    wc::own_player::install(in.hooks, in.base);
    wc::replica::start(in.base);
    wc::apply::start(in.base);
    wc::moments::start(in.base);
    wc::shared::start(in.base);
    wc::shared::set_save_writer(&world::terminal::wall::write_save);
    world::terminal::input::start(in.base);
    world::terminal::travel::install(in.hooks, in.base);
    world::terminal::travel::start(in.base);
    world::terminal::hud::clear();
    world::terminal::talk::clear();
    world::terminal::talk_remote::install(in.hooks, in.base);
}

void frame(bool, double, play::GameFrame*) {
    State& s = st();
    if (s.client) s.client->frame(now_s());
}

void game_frame(::Ctx* c) {
    State& s = st();
    if (!s.base || !s.client) return;
    const bool up = world::terminal::frame::stage_ready(s.base);
    world::terminal::wall::game_frame(up);
    {
        world::terminal::wall::OwnerScope own_scope;
        wc::own_player::game_frame(c, up, s.client->member(), false);
        wc::replica::game_frame(c, up, true, s.client->member());
        wc::apply::game_frame(c, up, true);
        wc::moments::game_frame(c, up);
        wc::shared::game_frame(up);
        world::terminal::travel::game_frame(c, up);
    }
    // Input (including native 0x8d Bag open), native 0xa9 / 0x27 talk & choice, and block outline / ability presentation
    // run OUTSIDE OwnerScope so the write-wall verifies zero R writes.
    world::terminal::input::game_frame(c, up);
    world::terminal::talk::game_frame(c, s.base, up);
    world::terminal::hud::game_frame(c, s.base, up);
}

void remove() {
    State& s = st();
    if (s.client) {
        fsapi::set_save_image_provider(nullptr, {});
        s.client_ptr.store(nullptr, std::memory_order_release);
        s.client->stop();
        wc::own_player::stop();
        wc::replica::stop();
        wc::moments::stop();
        wc::shared::set_save_writer(nullptr);
        wc::shared::stop();
        wc::apply::stop();
        world::terminal::input::stop();
        world::terminal::travel::stop();
        world::trip::reset();
        world::terminal::hud::clear();
        world::terminal::talk::clear();
        world::terminal::wall::remove();
        world::terminal::frame::remove();
        world::title::reset();
    }
    s.client.reset();
    s.base = 0;
}

}  // namespace

const Feature kTerminalClientFeature = {
    .name = "recompia_world",
    .install = &install,
    .remove = &remove,
    .frame = &frame,
    .game_frame = &game_frame,
};

#if NXRT_TESTTOOLS
int terminal_client_member() {
    auto* c = st().client_ptr.load(std::memory_order_acquire);
    return c ? c->member() : -1;
}
#endif

}  // namespace nxrt::games::pkp
