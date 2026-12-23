// SPDX-License-Identifier: GPL-3.0-or-later
// Clean-room terminal client area travel initiator & server-driven follower (pkp_terminal_travel.h).
#include "world/terminal/pkp_terminal_travel.h"

#include <atomic>
#include <chrono>
#include <mutex>
#include <string>

#include "core/pkp_guest.h"
#include "core/pkp_layout.h"
#include "nxrt/log.h"
#include "nxrt/services_api.h"
#include "world/client/pkp_world_apply.h"
#include "world/client/pkp_world_own_player.h"
#include "world/client/pkp_world_replica.h"
#include "world/shared/pkp_world_dream.h"
#include "world/shared/pkp_world_trip.h"
#include "world/terminal/pkp_terminal_frame.h"

namespace nxrt::games::pkp::world::terminal::travel {
namespace {

namespace L = layout;
namespace fsapi = nxrt::services::fsapi;
namespace wc = nxrt::games::pkp::world::client;
using proto::kTag;

constexpr double kReqCooldownSeconds = 3.0;

enum class Phase : uint8_t { Idle, WaitGo, NeedFile, Moving, WaitDone };

struct State {
    uint64_t base = 0;
    std::mutex mu;
    Phase phase = Phase::Idle;
    uint32_t travel_id = 0;
    trip::Move pending_move;
    int from_stage = -1;
    bool left_stage = false;
    double last_req_s = 0.0;
    std::atomic<bool> holding{false};
    std::vector<proto::Travel> out;
};

State& st() {
    static State s;
    return s;
}

double now_s() {
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

void queue_request(proto::Travel req, const char* why) {
    State& s = st();
    std::lock_guard<std::mutex> lk(s.mu);
    if (s.phase != Phase::Idle) return;
    const double t = now_s();
    if (s.last_req_s > 0.0 && (t - s.last_req_s) < kReqCooldownSeconds) return;
    s.last_req_s = t;
    req.type = proto::TravelType::Request;
    NXLOG_I(kTag, "terminal travel: requesting %s (stage %u, filer %u, index %u, w0..3=%u,%u,%u,%u)",
            why, static_cast<unsigned>(req.stage), static_cast<unsigned>(req.filer), req.index,
            req.w[0], req.w[1], req.w[2], req.w[3]);
    s.out.push_back(std::move(req));
}

// Area gate entry (0x7b0d80): if the door has a gate id -> route TravelType::Request(Gate) to server;
// if it's a non-gate room/building door (gate_stage == 0), let the game handle it naturally.
int on_gate_entry(::Ctx* c, uint64_t, void*) {
    const uint64_t base = st().base;
    if (!base) return 0;
    uint32_t idx = 0;
    const uint8_t stg = trip::gate_stage(c, base, c->x[0], &idx);
    NXLOG_I(kTag, "terminal travel: kGateEntry(0x%llx) -> stage=%u index=%u",
            static_cast<unsigned long long>(c->x[0]), static_cast<unsigned>(stg), idx);
    if (stg == 0) return 0;
    proto::Travel req;
    req.reason = proto::TravelReason::Gate;
    req.filer = static_cast<uint8_t>(trip::Filer::ByIndex);
    req.stage = stg;
    req.index = idx;
    queue_request(std::move(req), "area gate");
    return 1;
}

// Stage move filers (kMoveByStage 0xbd5a0 / kMoveByIndex 0xbda20):
// Allow our own trip::file() replay from server TravelType::Go; route local PC/Map/Home moves to server.
int on_filer(::Ctx* c, uint64_t addr, void*) {
    const uint64_t base = st().base;
    if (!base || trip::replaying()) return 0;
    const bool by_index = addr == base + L::kMoveByIndex;
    if (!frame::stage_ready(base)) {
        NXLOG_I(kTag, "terminal travel: allowing %s during bring-up (x1=%llu lr=main+0x%llx)",
                by_index ? "kMoveByIndex" : "kMoveByStage", static_cast<unsigned long long>(c->x[1]),
                static_cast<unsigned long long>(c->x[30] - base));
        return 0;
    }
    proto::Travel req;
    req.reason = by_index ? proto::TravelReason::Gate : proto::TravelReason::Map;
    req.filer = static_cast<uint8_t>(by_index ? trip::Filer::ByIndex : trip::Filer::ByStage);
    if (by_index) {
        req.index = static_cast<uint32_t>(c->x[1]);
        req.w[0] = static_cast<uint32_t>(c->x[2]);
        req.stage = trip::index_stage(c, base, req.index);
    } else {
        req.stage = static_cast<uint8_t>(c->x[1]);
        for (int i = 0; i < 4; ++i) req.w[i] = static_cast<uint32_t>(c->x[2 + i]);
    }
    c->x[0] = 0;
    if (req.stage == L::kStageCloudIsland) {
        NXLOG_I(kTag, "terminal travel: Cloud Island (stage %u) is not reachable in world mode", static_cast<unsigned>(req.stage));
        return 1;
    }
    queue_request(std::move(req), by_index ? "move-by-index" : "move-by-stage");
    return 1;
}

// Dream Island enter (0x9a50ac): route Dream Island requests to server for coordinated travel.
int on_dream_enter(::Ctx* c, uint64_t, void*) {
    const uint64_t base = st().base;
    if (!base || dream::replaying()) return 0;
    proto::Travel req;
    req.reason = proto::TravelReason::DreamEnter;
    req.filer = static_cast<uint8_t>(trip::Filer::ByStage);
    req.stage = L::kStageDreamOffline;
    req.w[2] = 1;
    req.dream_seed = static_cast<uint32_t>(c->x[2]);
    req.dream_theme = static_cast<uint16_t>(c->x[3]);
    req.dream_themed = static_cast<uint8_t>(c->x[4] & 1);
    req.dream_param = static_cast<uint16_t>(c->x[5]);
    req.dream_scale = c->v[0].f[0] > 0.0f ? c->v[0].f[0] : 1.0f;
    const int here = trip::stage(base);
    req.dream_return_stage = (here >= 1 && here <= trip::kMaxStage && here != L::kStageDreamIsland && here != L::kStageCloudIsland)
                                 ? static_cast<uint8_t>(here)
                                 : 1;
    queue_request(std::move(req), "Dream Island");
    return 1;
}

}  // namespace

void install(HookSet& hooks, uint64_t base) {
    trip::install(hooks, base, "client");
    hooks.add_entry(base + L::kGateEntry, &on_gate_entry);
    hooks.add_entry(base + L::kMoveByStage, &on_filer);
    hooks.add_entry(base + L::kMoveByIndex, &on_filer);
    hooks.add_entry(base + L::kDreamIslandEnter, &on_dream_enter);
    NXLOG_I(kTag, "terminal travel: installed (trip progress + gate/filer/dream hooks)");
}

void start(uint64_t base) {
    State& s = st();
    std::lock_guard<std::mutex> lk(s.mu);
    s.base = base;
    s.phase = Phase::Idle;
    s.travel_id = 0;
    s.from_stage = -1;
    s.left_stage = false;
    s.last_req_s = 0.0;
    s.holding.store(false, std::memory_order_release);
    s.out.clear();
}

void stop() {
    State& s = st();
    std::lock_guard<std::mutex> lk(s.mu);
    s.base = 0;
    s.phase = Phase::Idle;
    s.left_stage = false;
    s.holding.store(false, std::memory_order_release);
    s.out.clear();
}

bool holding() { return st().holding.load(std::memory_order_acquire); }

void on_message(const proto::Travel& t) {
    State& s = st();
    std::lock_guard<std::mutex> lk(s.mu);
    switch (t.type) {
        case proto::TravelType::Ask: {
            // Terminal client agrees to server-coordinated area travel.
            proto::Travel v;
            v.type = proto::TravelType::Vote;
            v.id = t.id;
            v.vote = proto::TravelVote::Yes;
            s.out.push_back(std::move(v));
            NXLOG_I(kTag, "terminal travel: voted Yes on travel #%u (stage %u)", t.id, static_cast<unsigned>(t.stage));
            break;
        }
        case proto::TravelType::Begin: {
            s.phase = Phase::WaitGo;
            s.travel_id = t.id;
            s.holding.store(true, std::memory_order_release);
            wc::own_player::on_travel();
            wc::replica::on_travel(true);
            wc::apply::on_travel();
            NXLOG_I(kTag, "terminal travel: Begin #%u (stage %u); holding positions", t.id, static_cast<unsigned>(t.stage));
            break;
        }
        case proto::TravelType::Go: {
            if (!t.snapshot.empty()) {
                proto::Snapshot snap;
                proto::SnapshotSizes sz;
                std::string why;
                if (proto::decode(t.snapshot.data(), t.snapshot.size(), &snap, &sz, &why)) {
                    std::vector<fsapi::SaveImageFile> files;
                    files.reserve(snap.files.size());
                    for (proto::SnapshotFile& f : snap.files) files.push_back({std::move(f.path), std::move(f.bytes)});
                    fsapi::update_save_images(std::move(files));
                } else {
                    NXLOG_W(kTag, "terminal travel: Go #%u snapshot decode failed: %s", t.id, why.c_str());
                }
            }
            if (t.stage == L::kStageDreamOffline) {
                dream::State ds;
                ds.seed = t.dream_seed;
                ds.theme = t.dream_theme;
                ds.themed = t.dream_themed;
                ds.param = t.dream_param;
                ds.scale = t.dream_scale > 0.0f ? t.dream_scale : 1.0f;
                ds.return_stage = t.dream_return_stage;
                dream::set_pending_enter(ds);
            }
            s.travel_id = t.id;
            s.pending_move.filer = static_cast<trip::Filer>(t.filer);
            s.pending_move.stage = t.stage;
            s.pending_move.index = t.index;
            for (int i = 0; i < 4; ++i) s.pending_move.w[i] = t.w[i];
            s.from_stage = s.base ? trip::stage(s.base) : -1;
            s.left_stage = false;
            s.phase = Phase::NeedFile;
            NXLOG_I(kTag, "terminal travel: Go #%u -> %s", t.id, trip::describe(s.pending_move).c_str());
            break;
        }
        case proto::TravelType::Cancel:
        case proto::TravelType::Done: {
            s.phase = Phase::Idle;
            s.left_stage = false;
            s.holding.store(false, std::memory_order_release);
            wc::replica::on_travel(false);
            NXLOG_I(kTag, "terminal travel: %s #%u", t.type == proto::TravelType::Done ? "Done" : "Cancel", t.id);
            break;
        }
        default:
            break;
    }
}

std::vector<proto::Travel> take_outgoing() {
    State& s = st();
    std::lock_guard<std::mutex> lk(s.mu);
    std::vector<proto::Travel> r;
    r.swap(s.out);
    return r;
}

void game_frame(::Ctx* c, bool stage_up) {
    State& s = st();
    std::lock_guard<std::mutex> lk(s.mu);
    if (!s.base) return;
    if (s.phase == Phase::NeedFile && stage_up) {
        std::string why;
        if (trip::idle(s.base, &why)) {
            if (s.pending_move.stage > 0 && s.pending_move.stage <= trip::kMaxStage)
                trip::set_visited(s.base, s.pending_move.stage, "server travel Go");
            if (trip::file(c, s.base, s.pending_move, &why)) {
                s.left_stage = false;
                s.phase = Phase::Moving;
                NXLOG_I(kTag, "terminal travel: filed #%u (%s)", s.travel_id, trip::describe(s.pending_move).c_str());
            } else {
                NXLOG_W(kTag, "terminal travel: file #%u refused (%s)", s.travel_id, why.c_str());
            }
        }
    } else if (s.phase == Phase::Moving) {
        if (!stage_up || !trip::idle(s.base)) {
            s.left_stage = true;
        } else if (s.left_stage) {
            const int cur = trip::stage(s.base);
            if (cur >= 0) {
                proto::Travel r;
                r.type = proto::TravelType::Ready;
                r.id = s.travel_id;
                r.stage = static_cast<uint8_t>(cur);
                s.out.push_back(std::move(r));
                s.phase = Phase::WaitDone;
                NXLOG_I(kTag, "terminal travel: arrived at stage %d, sent Ready for #%u", cur, s.travel_id);
            }
        }
    }
}

}  // namespace nxrt::games::pkp::world::terminal::travel
