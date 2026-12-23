// SPDX-License-Identifier: GPL-3.0-or-later
// World server: the session layer's area travel (pkp_world_server.h; modding-docs world-server/P7-NOTES.md). D2: the whole server is in
// one area. A move asked by a player (Request), the server's own story (travel::take_requests) or the console is put to every streaming
// player (Ask; the asker counts as yes); the vote (travel_vote.h, owner O1) passes or a No cancels it (Cancel names who). On a pass every
// streaming player gets Begin (its stream stops, its positions are dropped, its talk ends), the records' positions and the bodies' targets
// are forgotten (they name the old area), and the server's game makes the move (travel.h). Once it arrived, a world save is asked; its
// files go to every travelling player in Go, which makes the same move on its own game from them; its Ready gets it a Place beside the
// arrival, the whole stream again (start_stream, the arrival save's region catch-up) and Done. Each wait has a deadline: the vote
// kVoteSeconds (non-voters count as yes), the server's move travel::kFileWaitSeconds / kMoveSeconds, the save kTravelSnapshotSeconds,
// each Ready kTravelReadySeconds; past one the players still travelling are dropped (their slots held, so a rejoin gets the new area).
#include "world/server/pkp_world_server.h"

#include <cstdarg>
#include <cstdio>
#include <cstring>

#include "core/pkp_layout.h"
#include "nxrt/log.h"
#include "world/server/pkp_world_bodies.h"
#include "world/server/pkp_world_records.h"
#include "world/server/pkp_world_talks.h"
#include "world/server/pkp_world_travel.h"

namespace nxrt::games::pkp::world::server {
namespace {

namespace wl = nxrt::world_link;
using proto::kTag;

std::string tfmt(const char* f, ...) __attribute__((format(printf, 1, 2)));
std::string tfmt(const char* f, ...) {
    char b[512];
    va_list ap;
    va_start(ap, f);
    std::vsnprintf(b, sizeof b, f, ap);
    va_end(ap);
    return b;
}

trip::Move move_of(const proto::Travel& t) {
    trip::Move m;
    m.filer = t.filer == 2 ? trip::Filer::ByIndex : trip::Filer::ByStage;
    m.stage = t.stage;
    m.index = t.index;
    std::memcpy(m.w, t.w, sizeof m.w);
    return m;
}

}  // namespace

void Server::travel_send(Slot& s, proto::Travel t) {
    t.id = tmove_.id;
    t.reason = tmove_.reason;
    t.requester = tmove_.requester;
    t.filer = tmove_.filer;
    t.stage = tmove_.stage;
    t.index = tmove_.index;
    std::memcpy(t.w, tmove_.w, sizeof t.w);
    t.dream_seed = tmove_.dream_seed;
    t.dream_theme = tmove_.dream_theme;
    t.dream_themed = tmove_.dream_themed;
    t.dream_param = tmove_.dream_param;
    t.dream_scale = tmove_.dream_scale;
    t.dream_return_stage = tmove_.dream_return_stage;
    send_reliable(s, proto::Kind::Travel, proto::encode(t));
}

std::string Server::travel(const trip::Move& m) { return travel_request(m, proto::TravelReason::Console, proto::kTravelByServer, "the console"); }

std::string Server::dream_enter(uint32_t seed, uint16_t theme, uint8_t themed) {
    trip::Move m;
    // Offline Dream Island loads stage 0xc with w4 = 1 (GM + 0x41 = 1); loader state 11 (0xb2748) & 27 (0xb2834) run 0x99ae98 (#1270).
    m.stage = layout::kStageDreamOffline;
    m.w[2] = 1;
    dream::State ds;
    ds.seed = seed ? seed : 1u;
    ds.theme = theme ? theme : 1u;
    ds.themed = themed ? 1 : 0;
    const int here = trip::stage(main_base_);
    ds.return_stage = (here >= 1 && here <= trip::kMaxStage && here != layout::kStageDreamIsland && here != layout::kStageCloudIsland)
                          ? static_cast<uint8_t>(here)
                          : 1;
    return travel_request(m, proto::TravelReason::DreamEnter, proto::kTravelByServer, "the console", ds);
}

std::string Server::dream_leave() {
    if (!dream::active(main_base_)) return "dream leave: refused: not on Dream Island";
    const uint8_t ret = dream::read_return_stage(main_base_);
    trip::Move m;
    m.stage = ret;
    m.w[2] = 1;
    dream::State ds;
    dream::read_memory(main_base_, &ds);
    ds.return_stage = ret;
    return travel_request(m, proto::TravelReason::DreamLeave, proto::kTravelByServer, "the console", ds);
}

std::string Server::travel_request(const trip::Move& m, proto::TravelReason reason, uint8_t requester, const std::string& who,
                                   const dream::State& dream_state) {
    auto refuse = [&](const std::string& why) {
        NXLOG_I(kTag, "server travel: %s's %s request %s refused: %s", who.c_str(), proto::reason_name(reason), trip::describe(m).c_str(), why.c_str());
        if (requester < kPlayerSlots && slots_[requester].state == Slot::Connected) {
            proto::Travel t;
            t.type = proto::TravelType::Cancel;
            t.text = why;
            t.stage = m.stage;
            t.requester = requester;
            send_reliable(slots_[requester], proto::Kind::Travel, proto::encode(t));
        }
        return "travel: refused: " + why;
    };
    if (tstate_ != TravelState::None) return refuse("another move is being decided or made");
    if (m.stage < 1 || m.stage > trip::kMaxStage) return refuse(tfmt("stage %u is not an area", m.stage));
    if (m.stage == layout::kStageCloudIsland) return refuse("Cloud Island is not reachable on a world server");
    // #1270: offline stage 0xc + w4=1 + loader state 11 apply + function flag 0x1d now advances 0x99ae98 through phases 1..5
    // (submitting 0x202408 terrain gen), but phase 6 stalls waiting for the async generator job completion word during loader state 22.
    // Keep refused until the phase-6 job wait is resolved.
    if (reason == proto::TravelReason::DreamEnter)
        return refuse("Dream Island trips are not in this build yet (" + dream::describe(dream_state) + ")");
    const int here = trip::stage(main_base_);
    if (reason != proto::TravelReason::DreamEnter && reason != proto::TravelReason::DreamLeave && here == m.stage)
        return refuse(tfmt("the world is in stage %u already", m.stage));
    if (travel::busy()) return refuse("the server's game is still making the last move");
    tmove_ = proto::Travel{};
    tmove_.id = ++travel_id_;
    tmove_.reason = reason;
    tmove_.requester = requester;
    tmove_.filer = m.filer == trip::Filer::ByIndex ? 2 : 1;
    tmove_.stage = m.stage;
    tmove_.index = m.index;
    std::memcpy(tmove_.w, m.w, sizeof tmove_.w);
    tmove_.dream_seed = dream_state.seed;
    tmove_.dream_theme = dream_state.theme;
    tmove_.dream_themed = dream_state.themed;
    tmove_.dream_param = dream_state.param;
    tmove_.dream_scale = dream_state.scale;
    tmove_.dream_return_stage = dream_state.return_stage;
    tasker_ = who;
    std::array<bool, travel_vote::kVoters> voters{};
    std::array<std::string, travel_vote::kVoters> names{};
    int asked = 0;
    for (int i = 0; i < kPlayerSlots; ++i) {
        names[i] = slots_[i].name;
        voters[i] = slots_[i].state == Slot::Connected && slots_[i].streaming;
        asked += voters[i];
    }
    NXLOG_I(kTag, "server travel %u: %s asks (%s) for %s from stage %d: %d players vote", tmove_.id, who.c_str(), proto::reason_name(reason),
            trip::describe(m).c_str(), here, asked);
    tstate_ = TravelState::Voting;
    tstate_s_ = now_s_;
    vote_.start(tmove_.id, voters, names, now_s_);
    if (requester < kPlayerSlots) vote_.answer(requester, proto::TravelVote::Yes, now_s_);   // the asker wants to go
    for (int i = 0; i < kPlayerSlots; ++i) {
        if (!voters[i] || i == requester) continue;
        proto::Travel t;
        t.type = proto::TravelType::Ask;
        t.wait_s = static_cast<uint16_t>(travel_vote::kVoteSeconds);
        t.text = who;
        travel_send(slots_[i], t);
    }
    return tfmt("travel %u: %s asked; %d players vote (%.0f s)", tmove_.id, trip::describe(m).c_str(), asked, travel_vote::kVoteSeconds);
}

void Server::on_travel(Slot& s, const uint8_t* body, size_t n) {
    proto::Travel t;
    std::string why;
    const int slot = static_cast<int>(&s - slots_.data());
    if (!proto::decode(body, n, &t, &why)) {
        NXLOG_I(kTag, "server travel: a message from %s (slot %d) refused: %s", s.name.c_str(), slot, why.c_str());
        return;
    }
    NXLOG_I(kTag, "server travel: %s from %s (slot %d): move %u, %s stage %u index %u w2 %u, vote %u", proto::travel_name(t.type), s.name.c_str(), slot,
            t.id, t.filer == 2 ? "by index" : "by stage", t.stage, t.index, t.w[0], static_cast<unsigned>(t.vote));
    switch (t.type) {
        case proto::TravelType::Request: {
            if (!s.streaming) {
                NXLOG_I(kTag, "server travel: %s's request dropped: its stream is not running (joining or travelling)", s.name.c_str());
                return;
            }
            dream::State ds;
            ds.seed = t.dream_seed;
            ds.theme = t.dream_theme;
            ds.themed = t.dream_themed;
            ds.param = t.dream_param;
            ds.scale = t.dream_scale > 0.0f ? t.dream_scale : 1.0f;
            ds.return_stage = t.dream_return_stage ? t.dream_return_stage : dream::read_return_stage(main_base_);
            trip::Move mv = move_of(t);
            if (t.reason == proto::TravelReason::DreamEnter) {
                mv.filer = trip::Filer::ByStage;
                mv.stage = layout::kStageDreamOffline;
                mv.w[0] = mv.w[1] = mv.w[3] = 0;
                mv.w[2] = 1;
                if (!ds.seed) ds.seed = 1u;
                if (!ds.theme) ds.theme = 1u;
                const int here = trip::stage(main_base_);
                if (here >= 1 && here <= trip::kMaxStage && here != layout::kStageDreamIsland && here != layout::kStageCloudIsland)
                    ds.return_stage = static_cast<uint8_t>(here);
            } else if (t.reason == proto::TravelReason::DreamLeave) {
                mv.filer = trip::Filer::ByStage;
                mv.stage = ds.return_stage;
                mv.w[2] = 1;
            }
            travel_request(mv, t.reason, static_cast<uint8_t>(slot), s.name, ds);
            return;
        }
        case proto::TravelType::Vote:
            if (tstate_ != TravelState::Voting || t.id != tmove_.id) {
                NXLOG_I(kTag, "server travel: %s's vote on move %u is late (now: move %u, state %u): dropped", s.name.c_str(), t.id, tmove_.id,
                        static_cast<unsigned>(tstate_));
                return;
            }
            vote_.answer(static_cast<unsigned>(slot), t.vote, now_s_);
            return;
        case proto::TravelType::Ready:
            if (!s.travelling || t.id != tmove_.id || !s.go_s) {
                NXLOG_I(kTag, "server travel: %s's Ready for move %u does not match (travelling %d, move %u, go sent %d): dropped", s.name.c_str(),
                        t.id, s.travelling ? 1 : 0, tmove_.id, s.go_s ? 1 : 0);
                return;
            }
            travel_ready(s);
            return;
        default:
            NXLOG_I(kTag, "server travel: %s from a client is not a client's message: dropped", proto::travel_name(t.type));
            return;
    }
}

void Server::travel_begin() {
    int n = 0;
    for (int i = 0; i < kPlayerSlots; ++i) {
        Slot& s = slots_[i];
        if (s.state != Slot::Connected || !s.streaming) continue;
        proto::Travel t;
        t.type = proto::TravelType::Begin;
        travel_send(s, t);
        s.streaming = false;
        s.travelling = true;
        s.placed = false;
        s.go_s = 0;
        s.travel_pos_dropped = 0;
        s.sent.clear();
        talks::gone(static_cast<unsigned>(i), "area travel");
        ++n;
    }
    records::clear_positions("area travel");
    bodies::on_travel();
    const bool map = tmove_.reason == proto::TravelReason::Map;
    dream::State ds;
    ds.seed = tmove_.dream_seed;
    ds.theme = tmove_.dream_theme;
    ds.themed = tmove_.dream_themed;
    ds.param = tmove_.dream_param;
    ds.scale = tmove_.dream_scale > 0.0f ? tmove_.dream_scale : 1.0f;
    ds.return_stage = tmove_.dream_return_stage;
    travel::begin(tmove_.id, move_of(tmove_), map, tmove_.reason, tmove_.requester, ds);
    tstate_ = TravelState::Moving;
    tstate_s_ = now_s_;
    NXLOG_I(kTag, "server travel %u: agreed: %d players follow; the server's game moves first", tmove_.id, n);
}

void Server::travel_end_all(const std::string& why) {
    NXLOG_W(kTag, "server travel %u: cannot finish (%s): every travelling player is dropped (held), a rejoin gets the world as it is",
            tmove_.id, why.c_str());
    for (int i = 0; i < kPlayerSlots; ++i) {
        Slot& s = slots_[i];
        if (s.state != Slot::Connected || !s.travelling) continue;
        link_->close(s.conn, proto::kByeSlotLost, "the area move failed: " + why);
        s.state = Slot::Held;   // as a drop: the body and record stay for the rejoin
        s.conn = 0;
        s.awaiting = s.streaming = s.travelling = false;
        s.since_s = now_s_;
        NXLOG_I(kTag, "server travel %u: %s (slot %d) dropped, slot held %.0f s", tmove_.id, s.name.c_str(), i, kHoldSeconds);
    }
    tstate_ = TravelState::None;
    tbody_.reset();
}

bool Server::travel_snapshot(const snapshot::Result& r) {
    if (tstate_ != TravelState::Packing) return false;
    if (!r.ok) {
        travel_end_all("the new area's save failed: " + r.why);
        return true;
    }
    tbody_ = r.body;
    tgen_ = r.gen;
    tstate_ = TravelState::Following;
    tstate_s_ = now_s_;
    int sent = 0;
    for (int i = 0; i < kPlayerSlots; ++i) {
        Slot& s = slots_[i];
        if (s.state != Slot::Connected || !s.travelling) continue;
        proto::Travel t;
        t.type = proto::TravelType::Go;
        t.snapshot.assign(r.body->begin(), r.body->end());
        travel_send(s, t);
        s.go_s = now_s_;
        ++sent;
    }
    NXLOG_I(kTag, "server travel %u: the new area's save (snapshot %u, %zu bytes packed, %zu raw) goes to %d travelling players in Go", tmove_.id,
            r.id, r.body->size(), r.sizes.raw, sent);
    if (!sent) {
        tstate_ = TravelState::None;
        NXLOG_I(kTag, "server travel %u: over (nobody follows)", tmove_.id);
    }
    return true;
}

void Server::travel_ready(Slot& s) {
    const int slot = static_cast<int>(&s - slots_.data());
    float at[3] = {tat_[0] + kTravelSpacing * static_cast<float>(slot), tat_[1], tat_[2]};
    records::set_position(s.uuid, at, theading_);   // start_stream's Place
    s.travelling = false;
    NXLOG_I(kTag, "server travel %u: %s (slot %d) arrived %.1f s after its Go: placed at %.1f %.1f %.1f, its stream starts", tmove_.id,
            s.name.c_str(), slot, now_s_ - s.go_s, at[0], at[1], at[2]);
    s.go_s = 0;
    talks::seat(static_cast<unsigned>(slot), s.name);   // the name its texts' <pname;N> tags get, as at the join
    start_stream(s, tgen_);
    proto::Travel t;
    t.type = proto::TravelType::Done;
    travel_send(s, t);
    bool left = false;
    for (const Slot& o : slots_) left |= o.state == Slot::Connected && o.travelling;
    if (!left) {
        tstate_ = TravelState::None;
        tbody_.reset();
        NXLOG_I(kTag, "server travel %u: over: every player is in stage %d", tmove_.id, trip::stage(main_base_));
    }
}

void Server::travel_frame() {
    for (const travel::Request& r : travel::take_requests())
        travel_request(r.move, r.reason, proto::kTravelByServer, "the server's own game (" + r.why + ")", r.dream);
    for (int i = 0; i < kPlayerSlots; ++i)   // a voter that left no longer counts; a travelling player that left is no longer waited on
        if (slots_[i].state != Slot::Connected) {
            vote_.drop(static_cast<unsigned>(i), "not connected");
            slots_[i].travelling = false;
        }
    switch (tstate_) {
        case TravelState::None: return;
        case TravelState::Voting: {
            std::string who;
            const travel_vote::Outcome o = vote_.decide(now_s_, &who);
            if (o == travel_vote::Outcome::Pending) return;
            if (o == travel_vote::Outcome::Refused) {
                NXLOG_I(kTag, "server travel %u: cancelled: %s said no; every player is told", tmove_.id, who.c_str());
                for (Slot& s : slots_) {
                    if (s.state != Slot::Connected || !s.streaming) continue;
                    proto::Travel t;
                    t.type = proto::TravelType::Cancel;
                    t.text = who + " said no";
                    travel_send(s, t);
                }
                notes_.push_back(tfmt("travel %u refused: %s said no", tmove_.id, who.c_str()));
                tstate_ = TravelState::None;
                return;
            }
            travel_begin();
            return;
        }
        case TravelState::Moving: {
            travel::Result r;
            if (!travel::take_result(&r)) return;   // travel.h's own deadlines end every wait with a result
            if (!r.ok) {
                notes_.push_back(tfmt("travel %u failed: %s", tmove_.id, r.why.c_str()));
                if (r.move_s == 0) {
                    // the server's game never left: the players are still in the old area with it; their streams start again
                    NXLOG_W(kTag, "server travel %u: the server's game did not move (%s): the players' streams start again where they are", tmove_.id,
                            r.why.c_str());
                    for (int i = 0; i < kPlayerSlots; ++i) {
                        Slot& s = slots_[i];
                        if (s.state != Slot::Connected || !s.travelling) continue;
                        proto::Travel t;
                        t.type = proto::TravelType::Cancel;
                        t.text = "the server could not make the move: " + r.why;
                        travel_send(s, t);
                        s.travelling = false;
                        talks::seat(static_cast<unsigned>(i), s.name);
                        start_stream(s, 0);
                    }
                    tstate_ = TravelState::None;
                    return;
                }
                travel_end_all(r.why);
                return;
            }
            std::memcpy(tat_, r.at, sizeof tat_);
            theading_ = r.heading;
            notes_.push_back(tfmt("travel %u: the server is in stage %d (%.1f s)", tmove_.id, r.stage, r.move_s));
            tstate_ = TravelState::Packing;
            tstate_s_ = now_s_;
            records::flush(now_s_, true, "area travel arrival");
            snapshot::ask("area travel " + std::to_string(tmove_.id) + " arrival");
            return;
        }
        case TravelState::Packing:
            if (now_s_ - tstate_s_ > kTravelSnapshotSeconds)
                travel_end_all(tfmt("the new area's save did not finish within %.0f s", kTravelSnapshotSeconds));
            return;
        case TravelState::Following:
            for (int i = 0; i < kPlayerSlots; ++i) {
                Slot& s = slots_[i];
                if (s.state != Slot::Connected || !s.travelling || !s.go_s || now_s_ - s.go_s <= kTravelReadySeconds) continue;
                NXLOG_W(kTag, "server travel %u: %s (slot %d) did not arrive within %.0f s of its Go: dropped, slot held %.0f s", tmove_.id,
                        s.name.c_str(), i, kTravelReadySeconds, kHoldSeconds);
                link_->close(s.conn, proto::kByeSlotLost, "did not arrive in the new area in time");
                s.state = Slot::Held;
                s.conn = 0;
                s.awaiting = s.streaming = s.travelling = false;
                s.since_s = now_s_;
                talks::gone(static_cast<unsigned>(i), "travel: did not arrive");
            }
            {
                bool left = false;
                for (const Slot& o : slots_) left |= o.state == Slot::Connected && o.travelling;
                if (!left) {
                    tstate_ = TravelState::None;
                    tbody_.reset();
                    NXLOG_I(kTag, "server travel %u: over (no player still travelling)", tmove_.id);
                }
            }
            if (now_s_ - tlog_s_ >= 10.0) {
                tlog_s_ = now_s_;
                for (int i = 0; i < kPlayerSlots; ++i)
                    if (slots_[i].state == Slot::Connected && slots_[i].travelling)
                        NXLOG_I(kTag, "server travel %u: waiting for %s (slot %d) to arrive: %.0f s since its Go (at most %.0f)", tmove_.id,
                                slots_[i].name.c_str(), i, now_s_ - slots_[i].go_s, kTravelReadySeconds);
            }
            return;
    }
}

}  // namespace nxrt::games::pkp::world::server
