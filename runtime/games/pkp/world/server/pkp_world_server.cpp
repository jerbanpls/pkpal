// SPDX-License-Identifier: GPL-3.0-or-later
// World server: the session layer (pkp_world_server.h).
#include "world/server/pkp_world_server.h"

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>

#include "core/pkp_layout.h"
#include "nxrt/build_id.h"
#include "nxrt/entropy.h"
#include "nxrt/log.h"
#include "nxrt/text.h"
#include "world/server/pkp_world_actions.h"
#include "world/server/pkp_world_backups.h"
#include "world/server/pkp_world_bodies.h"
#include "world/server/pkp_world_photo.h"
#include "world/server/pkp_world_moments.h"
#include "world/server/pkp_world_dirty.h"
#include "world/server/pkp_world_entities.h"
#include "world/server/pkp_world_executor.h"
#include "world/server/pkp_world_followers.h"
#include "world/server/pkp_world_player_data.h"
#include "world/server/pkp_world_records.h"
#include "world/server/pkp_world_regions.h"
#include "world/server/pkp_world_snapshot.h"
#include "world/server/pkp_world_talks.h"

namespace nxrt::games::pkp::world::server {
namespace {

namespace wl = nxrt::world_link;
using proto::kTag;
constexpr double kStatusLogSeconds = 60.0;   // the status block in the log while players are connected
constexpr float kJumpUnits = 300.0f;         // one position further than this from the last (a run is ~25 units per 50 ms) is logged

std::string short_uuid(const std::string& u) { return u.size() > 8 ? u.substr(0, 8) : u; }

std::string fmt(const char* f, ...) __attribute__((format(printf, 1, 2)));
std::string fmt(const char* f, ...) {
    char b[512];
    va_list ap;
    va_start(ap, f);
    std::vsnprintf(b, sizeof b, f, ap);
    va_end(ap);
    return b;
}

}  // namespace

bool Server::start(const Config& cfg, uint64_t main_base, std::string* err) {
    cfg_ = cfg;
    main_base_ = main_base;
    cap_ = std::clamp(cfg.max_players, 1, kPlayerSlots);
    while (!session_) entropy::fill(&session_, sizeof session_);
    wl::Options o;
    o.log_tag = "wlink";
    o.port = cfg.port;
    o.max_conns = static_cast<size_t>(kPlayerSlots) + 2;   // room to answer a full server's extra joins with our own reason
    o.relay_address = cfg.relay_address;
    o.relay_id = cfg.server_id;
    link_ = wl::Endpoint::listen(o, err);
    if (!link_) return false;
    records::load();
    player_data::load();
    if (cfg.max_players > kPlayerSlots)
        NXLOG_W(kTag, "server: world_max_players = %d, but the game has %d player slots: at most %d players", cfg.max_players, kPlayerSlots, cap_);
    NXLOG_I(kTag, "server: session %08x on UDP port %u, up to %d players, password %s, protocol %u", session_,
            static_cast<unsigned>(link_->local_port()), cap_, cfg.password.empty() ? "none" : "set", static_cast<unsigned>(proto::kProtocolVersion));
    return true;
}

void Server::ensure_local_hello() {
    if (have_local_) return;
    local_ = proto::local_hello(main_base_);
    have_local_ = !local_.main_build.empty();
    NXLOG_I(kTag, "server: build runtime %s, main %s, sites %s (binary %s)%s", local_.runtime_build.c_str(), local_.main_build.c_str(),
            local_.sites.c_str(), nxrt::runtime_build_id().c_str(),
            have_local_ ? "" : " (main not loaded yet: joins are refused until it is)");
}

Server::Slot* Server::slot_of(wl::ConnId conn) {
    for (Slot& s : slots_)
        if (s.state == Slot::Connected && s.conn == conn) return &s;
    return nullptr;
}

int Server::players() const {
    int n = 0;
    for (const Slot& s : slots_) n += s.state == Slot::Connected;
    return n;
}

int Server::pick_slot(const std::string& uuid) const {
    for (int i = 0; i < kPlayerSlots; ++i)   // a held slot of the same player first: its rejoin
        if (slots_[i].state == Slot::Held && slots_[i].uuid == uuid) return i;
    int seated = 0;
    for (const Slot& s : slots_) seated += s.state != Slot::Free;
    if (seated >= cap_) return -1;
    for (int i : kSeatOrder)
        if (slots_[i].state == Slot::Free) return i;
    return -1;
}

void Server::free_slot(Slot& s, const char* why) {
    const unsigned slot = static_cast<unsigned>(&s - slots_.data());
    bodies::unseat(slot, s.name + " " + short_uuid(s.uuid) + " (" + why + ")");
    entities::seat(slot, false);   // its body's despawn goes to every client with the next sample
    actions::unseat(slot);
    executor::on_leave(static_cast<int>(slot));
    talks::gone(slot, why);
    followers::unseat(slot, why);
    player_data::unseat(slot);
    records::flush(now_s_, true, why);
    player_data::flush(now_s_, true, why);
    s = Slot{};
}

void Server::refuse(wl::ConnId conn, const std::string& peer, const std::string& who, uint16_t code, const std::string& text) {
    NXLOG_I(kTag, "server: join of %s from %s refused: %s (code 0x%x): %s", who.c_str(), peer.c_str(), proto::code_name(code),
            static_cast<unsigned>(code), text.c_str());
    link_->refuse(conn, code, text);
}

void Server::on_request(const wl::Event& e) {
    ensure_local_hello();
    proto::Hello h;
    std::string why;
    if (!proto::decode(e.data, &h, &why)) return refuse(e.conn, e.peer, "?", proto::kRefuseBadHello, why);
    const std::string who = (h.name.empty() ? std::string("(no name)") : h.name) + " " + short_uuid(h.uuid);
    if (!have_local_) return refuse(e.conn, e.peer, who, proto::kRefuseMainBuild, "the server is still starting; try again in a moment");
    if (const uint16_t c = proto::check_build(h, local_, &why)) {
        NXLOG_I(kTag, "server: %s builds: runtime %s main %s sites %s", who.c_str(), h.runtime_build.c_str(), h.main_build.c_str(), h.sites.c_str());
        return refuse(e.conn, e.peer, who, c, why);
    }
    if (!proto::valid_uuid(h.uuid)) return refuse(e.conn, e.peer, who, proto::kRefuseBadUuid, "the player UUID is not 32 hex digits");
    if (!cfg_.password.empty() && h.password != cfg_.password)
        return refuse(e.conn, e.peer, who, proto::kRefusePassword, h.password.empty() ? "this server needs a password" : "wrong password");
    for (Slot& s : slots_) {
        // The same player again while its old connection still counts: a client that crashed or was killed restarts well inside the
        // link's timeout. The new join wins: the old connection is closed and its slot held, so the join below is that slot's rejoin.
        if (s.state != Slot::Connected || s.uuid != h.uuid) continue;
        NXLOG_I(kTag, "server: %s joins again from %s while its old connection %u (slot %d, from %s, %.1f s) still counts: the old one is "
                      "closed and the new one takes the slot", who.c_str(), e.peer.c_str(), s.conn, static_cast<int>(&s - slots_.data()),
                s.peer.c_str(), now_s_ - s.since_s);
        link_->close(s.conn, proto::kByeSlotLost, "the same player joined again from " + e.peer);
        s.state = Slot::Held;
        s.conn = 0;
        s.awaiting = false;
        s.streaming = false;
        s.since_s = now_s_;
    }
    const int i = pick_slot(h.uuid);
    if (i < 0) return refuse(e.conn, e.peer, who, proto::kRefuseFull, fmt("the server is full (%d of %d players)", players(), cap_));
    Slot& s = slots_[i];
    const bool rejoin = s.state == Slot::Held;
    const double held = rejoin ? now_s_ - s.since_s : 0;
    s.state = Slot::Connected;
    s.uuid = h.uuid;
    s.name = h.name;
    s.peer = e.peer;
    s.conn = e.conn;
    s.since_s = now_s_;
    ++s.joins;
    const records::Record* prev = records::find(h.uuid);
    const bool existed = prev != nullptr;
    const std::string want_name = !h.name.empty() ? h.name : (existed && !prev->name.empty() ? prev->name : std::string("Player"));
    records::Record& rec = records::touch(h.uuid, want_name);
    const std::string shown = !rec.name.empty() ? rec.name : want_name;
    s.name = shown;
    proto::Welcome w;
    w.slot = static_cast<uint8_t>(i);   // the PM slot = the player's member index
    w.max_players = static_cast<uint8_t>(cap_);
    w.players = static_cast<uint8_t>(players());
    w.session = session_;
    w.tick_hz = static_cast<uint16_t>(tick_hz_ + 0.5);
    w.name = shown;
    w.flags = existed ? proto::kWelcomeKnown : 0;
    if (!link_->accept(e.conn, proto::encode(w))) {
        NXLOG_W(kTag, "server: %s: the link no longer waits for this join (connection %u); slot %d freed", who.c_str(), e.conn, w.slot);
        if (rejoin) free_slot(s, "rejoin lost before the welcome");
        else s = Slot{};
        return;
    }
    if (rejoin)
        NXLOG_I(kTag, "server: %s rejoined slot %d from %s after %.1f s away (build %s, join %u; players %d/%d)", who.c_str(), w.slot,
                e.peer.c_str(), held, h.runtime_build.c_str(), s.joins, players(), cap_);
    else
        NXLOG_I(kTag, "server: %s (UUID %s) joined slot %d from %s (build %s, connection %u; players %d/%d)", who.c_str(), h.uuid.c_str(),
                w.slot, e.peer.c_str(), h.runtime_build.c_str(), e.conn, players(), cap_);
    if (!existed) records::flush(now_s_, true, "new player record");
    if (h.look.size() == layout::kLookBytes) records::set_look(h.uuid, h.look, "sent in the hello");
    else NXLOG_I(kTag, "server: %s sent no look (%zu bytes); %s", who.c_str(), h.look.size(),
                 rec.look.empty() ? "its body gets the game's random look, recorded as its own" : "the record's look is used");
    bodies::Seating seating;
    seating.who = who;
    seating.uuid = h.uuid;
    seating.look = rec.look;
    seating.has_pos = rec.has_pos;
    std::memcpy(seating.pos, rec.pos, sizeof seating.pos);
    seating.heading = rec.heading;
    bodies::seat(static_cast<unsigned>(i), seating);   // a held slot keeps its body
    entities::seat(static_cast<unsigned>(i), true);
    actions::seat(static_cast<unsigned>(i), who, rec.has_bag, rec.bag);   // a rejoin of a held slot: the record has its last bag
    // the talks' <pname;N> tags and the acting scope's m_PlayerName get the player's own name; `who` (name + UUID head) is a log label
    talks::seat(static_cast<unsigned>(i), shown);
    player_data::seat(static_cast<unsigned>(i), h.uuid, shown, who);
    followers::seat(static_cast<unsigned>(i), h.uuid, who);
    s.placed = false;
    s.unplaced_rx = 0;
    s.have_last = false;
    s.pos_rx = s.pos_rx_logged = s.pos_stale = 0;   // a rejoining client counts its positions from 1 again
    s.pos_seq = 0;
    s.pos_last_s = 0;
    s.absent = false;
    s.streaming = false;
    s.travelling = false;
    s.go_s = 0;
    s.sent.clear();
    s.awaiting = true;
    s.asked_s = now_s_;
    snapshot::ask((rejoin ? "rejoin of " : "join of ") + who);
}

void Server::on_disconnected(const wl::Event& e) {
    Slot* s = slot_of(e.conn);
    if (!s) {   // a refused join, or one the link refused for us
        NXLOG_D(kTag, "server: connection %u from %s ended before a join: %s (%s)", e.conn, e.peer.c_str(), wl::reason_name(e.reason), e.text.c_str());
        return;
    }
    const int slot = static_cast<int>(s - slots_.data());
    const double stayed = now_s_ - s->since_s;
    const bool clean = e.reason == wl::Reason::Closed || (e.reason == wl::Reason::PeerClosed && e.code == proto::kByeClientQuit);
    if (clean) {
        NXLOG_I(kTag, "server: %s %s left slot %d after %.1f s: %s (code 0x%x %s: %s); slot free", s->name.c_str(), short_uuid(s->uuid).c_str(),
                slot, stayed, wl::reason_name(e.reason), static_cast<unsigned>(e.code), proto::code_name(e.code), e.text.c_str());
        free_slot(*s, "left");
    } else {
        NXLOG_I(kTag, "server: %s %s dropped from slot %d after %.1f s: %s (%s); the slot waits %.0f s for a rejoin", s->name.c_str(),
                short_uuid(s->uuid).c_str(), slot, stayed, wl::reason_name(e.reason), e.text.c_str(), kHoldSeconds);
        s->state = Slot::Held;   // the body stays for a rejoin
        // ... but nobody sees it until then: it stood streamed at its last spot for the whole hold, and a rejoin moved that "husk" to the
        // new place with its followers walking over (#1275). The rejoin's seat shows it again.
        entities::seat(static_cast<unsigned>(slot), false);
        s->absent = false;
        talks::gone(static_cast<unsigned>(slot), "dropped (slot held)");   // a talk does not wait for the rejoin
        executor::on_leave(slot);
        followers::release(static_cast<unsigned>(slot), "dropped (slot held)");   // PLAN 8: its followers stop
        s->conn = 0;
        s->awaiting = false;
        s->streaming = false;
        s->since_s = now_s_;
        records::flush(now_s_, true, "a drop");
    }
}

void Server::on_message(const wl::Event& e) {
    const proto::KindInfo* k = nullptr;
    const uint8_t* body = nullptr;
    size_t n = 0;
    std::string why;
    Slot* s = slot_of(e.conn);
    const std::string who = s ? s->name + " " + short_uuid(s->uuid) : "connection " + std::to_string(e.conn);
    if (!proto::parse(e.data, e.channel, &k, &body, &n, &why)) {
        NXLOG_I(kTag, "server: message from %s refused: %s", who.c_str(), why.c_str());
        return;
    }
    NXLOG_D(kTag, "server: %s from %s, %zu bytes", k->name, who.c_str(), n);
    if (k->kind == proto::Kind::Position && s) return on_position(*s, body, n);
    if (k->kind == proto::Kind::Intent && s) return on_intent(*s, body, n);
    if (k->kind == proto::Kind::Answer && s) return on_answer(*s, body, n);
    if (k->kind == proto::Kind::Travel && s) return on_travel(*s, body, n);   // P7 (pkp_world_server_travel.cpp)
    if (k->kind == proto::Kind::Photo && s) {   // H15 (pkp_world_photo.h)
        proto::Photo p;
        if (!proto::decode(body, n, &p, &why)) {
            NXLOG_I(kTag, "server: Photo from %s refused: %s", who.c_str(), why.c_str());
            return;
        }
        const unsigned slot = static_cast<unsigned>(s - slots_.data());
        photo::push(slot, who, std::move(p));
        return;
    }
    if (k->kind == proto::Kind::RawInput && s) {
        proto::RawInput ri;
        if (!proto::decode(body, n, &ri, &why)) {
            NXLOG_I(kTag, "server: RawInput from %s refused: %s", who.c_str(), why.c_str());
            return;
        }
        executor::on_raw_input(static_cast<int>(s - slots_.data()), ri);
        return;
    }
    ++unhandled_;   // counted, one line a second
    unhandled_last_ = std::string(k->name) + " from " + who;
}

void Server::frame(double now_s, uint64_t ticks) {
    if (!link_) return;
    now_s_ = now_s;
    if (started_s_ == 0) {
        started_s_ = now_s;
        rate_s_ = now_s;
        rate_ticks_ = ticks;
        status_log_s_ = now_s;
        ensure_local_hello();
        backups_.start({cfg_.autosave_minutes, cfg_.backup_every, cfg_.backups_kept}, now_s);
    }
    ticks_ = ticks;
    if (now_s - rate_s_ >= 1.0) {
        tick_hz_ = static_cast<double>(ticks - rate_ticks_) / (now_s - rate_s_);
        rate_s_ = now_s;
        rate_ticks_ = ticks;
    }
    for (const wl::Event& e : link_->poll()) {
        switch (e.kind) {
            case wl::Event::ConnectRequest: on_request(e); break;
            case wl::Event::Disconnected: on_disconnected(e); break;
            case wl::Event::Message: on_message(e); break;
            case wl::Event::Connected: break;   // a client's event; a server never gets it
        }
    }
    for (Slot& s : slots_) {
        if (s.state != Slot::Held || now_s - s.since_s < kHoldSeconds) continue;
        NXLOG_I(kTag, "server: %s %s did not come back within %.0f s; slot %d free", s.name.c_str(), short_uuid(s.uuid).c_str(), kHoldSeconds,
                static_cast<int>(&s - slots_.data()));
        free_slot(s, "did not come back");
    }
    // A seated player whose client sends no position (at the title through the game's own menu, loading, gone without a goodbye yet):
    // its body is hidden from every client and its followers let go until it sends one (the title case never ended the session).
    for (Slot& s : slots_) {
        if (s.state != Slot::Connected || !s.placed || s.travelling || s.absent || s.pos_last_s <= 0 || now_s - s.pos_last_s < kAbsentSeconds)
            continue;
        const int i = static_cast<int>(&s - slots_.data());
        s.absent = true;
        s.absent_s = now_s;
        entities::seat(static_cast<unsigned>(i), false);
        followers::release(static_cast<unsigned>(i), "absent (no position)");
        NXLOG_I(kTag, "server: %s (slot %d) sent no position for %.1f s (not travelling): its body is hidden from every client and its followers "
                      "let go until it sends one", s.name.c_str(), i, now_s - s.pos_last_s);
    }
    travel_frame();
    on_snapshot();
    // no timed autosave while an area travel runs (its save would land in the move; the arrival's save is asked by the travel)
    if (!stop_saving_ && tstate_ == TravelState::None && backups_.autosave_due(now_s, have_local_ && ticks_ > 60, snapshot::busy())) {
        records::flush(now_s, true, "timed autosave");
        player_data::flush(now_s, true, "timed autosave");
        snapshot::ask("timed autosave");
    }
    stream();
    for (const photo::Broadcast& b : photo::take_broadcasts()) {   // H15/H19: island photo placements to the streaming peers
        const std::vector<uint8_t> body = proto::encode(b.photo);
        const std::vector<uint8_t> msg = proto::frame(proto::Kind::Photo, body.data(), body.size());
        int sent = 0, skipped = 0;   // a joiner still awaiting its snapshot gets this placement in its catch-up instead
        for (size_t i = 0; i < slots_.size(); ++i) {
            if (i == b.from_slot || slots_[i].state != Slot::Connected) continue;
            if (slots_[i].awaiting || !slots_[i].streaming) {
                ++skipped;
                continue;
            }
            sent += link_->send(slots_[i].conn, wl::Channel::Reliable, msg) ? 1 : 0;
        }
        NXLOG_I(kTag, "photo: SENT PlaceSlot stage %u slot %u (%zu B, seq %u) from %s to %d peers (%d not streaming yet)",
                static_cast<unsigned>(b.stage), static_cast<unsigned>(b.photo.subject_or_slot), b.photo.image.size(), b.photo.seq,
                b.who.c_str(), sent, skipped);
    }
    for (const moments::Outgoing& o : moments::take_out()) {   // H16: send server-queued moments to the acting client
        if (o.slot >= slots_.size() || slots_[o.slot].state != Slot::Connected || slots_[o.slot].awaiting) continue;
        const std::vector<uint8_t> body = proto::encode(o.moment);
        const bool ok = link_->send(slots_[o.slot].conn, wl::Channel::Reliable,
                                    proto::frame(proto::Kind::Moment, body.data(), body.size()));
        NXLOG_I(kTag, "server: sent Moment %s seq %u to slot %u (%s)", proto::moment_type_name(o.moment.type),
                o.moment.seq, o.slot, ok ? "ok" : "COULD NOT be queued");
    }
    for (const executor::PromptOut& po : executor::take_prompts()) {
        if (po.slot < 0 || static_cast<size_t>(po.slot) >= slots_.size()) continue;
        Slot& s = slots_[po.slot];
        if (s.state != Slot::Connected || !s.streaming) continue;
        send_reliable(s, proto::Kind::Prompt, proto::encode(po.prompt));
    }
    for (const executor::CueOut& co : executor::take_cues()) {
        const std::vector<uint8_t> body = proto::encode(co.cue);
        if (co.slot < 0) {
            for (Slot& s : slots_)
                if (s.state == Slot::Connected && s.streaming) send_reliable(s, proto::Kind::Cue, body);
        } else if (static_cast<size_t>(co.slot) < slots_.size()) {
            Slot& s = slots_[co.slot];
            if (s.state == Slot::Connected && s.streaming) send_reliable(s, proto::Kind::Cue, body);
        }
    }
    if (!backups_.busy()) records::flush(now_s, false, "positions moved");
    if (unhandled_ != unhandled_logged_ && now_s - unhandled_log_s_ >= 1.0) {
        NXLOG_I(kTag, "server: %llu messages of kinds this build does not handle yet dropped (last: %s)",
                static_cast<unsigned long long>(unhandled_ - unhandled_logged_), unhandled_last_.c_str());
        unhandled_logged_ = unhandled_;
        unhandled_log_s_ = now_s;
    }
    if (players() && now_s - status_log_s_ >= kStatusLogSeconds) {
        status_log_s_ = now_s;
        for (const std::string& l : status_lines()) NXLOG_I(kTag, "status: %s", l.c_str());
    }
}

void Server::on_snapshot() {
    snapshot::Result r;
    if (!snapshot::take(&r)) return;
    if (stop_saving_ && !stop_saved_) {
        stop_saved_ = true;
        NXLOG_I(kTag, "server: the stop's world save %s (%.2f s after the stop was asked)", r.ok ? "is written" : ("FAILED: " + r.why).c_str(),
                now_s_ - stop_asked_s_);
    }
    const bool arrival = travel_snapshot(r);   // P7: the new area's save goes to the travelling players (Go)
    if (travel_holds_joins()) {
        // a save of the area the world is leaving: a joining player waits for the new area's (asked when the server arrives)
        for (const Slot& s : slots_)
            if (s.state == Slot::Connected && s.awaiting)
                NXLOG_I(kTag, "server: %s's join snapshot waits for the area travel's arrival save (this one is of the old area)", s.name.c_str());
        return;
    }
    int sent = 0, waiting = 0;
    for (Slot& s : slots_) waiting += s.state == Slot::Connected && s.awaiting;
    if (!r.ok && arrival) {
        for (Slot& s : slots_) {   // a joiner waiting for the arrival save: closed as for any failed save
            if (s.state != Slot::Connected || !s.awaiting) continue;
            link_->close(s.conn, proto::kByeNoSnapshot, "the server could not save its world for your join: " + r.why);
            s.awaiting = false;
        }
        return;
    }
    if (!r.ok) {
        NXLOG_W(kTag, "server: world save failed (%s); %d joining players are closed (no snapshot)", r.why.c_str(), waiting);
        for (Slot& s : slots_) {
            if (s.state != Slot::Connected || !s.awaiting) continue;
            link_->close(s.conn, proto::kByeNoSnapshot, "the server could not save its world for your join: " + r.why);
            s.awaiting = false;   // its Disconnected event frees the slot
        }
        if (console_save_) notes_.push_back("save failed: " + r.why);
        console_save_ = false;
        backups_.on_save_finished(false, r.why, 0, r.save_s);
        return;
    }
    for (Slot& s : slots_) {
        if (s.state != Slot::Connected || !s.awaiting) continue;
        const bool ok = link_->send(s.conn, wl::Channel::Reliable, proto::frame(proto::Kind::Snapshot, r.body->data(), r.body->size()));
        s.awaiting = false;
        NXLOG_I(kTag, "server: snapshot %u (%zu bytes packed, %zu raw, packed in %.0f ms; save %.2f s) %s %s in slot %d, %.2f s after its join",
                r.id, r.body->size(), r.sizes.raw, r.sizes.ms, r.save_s, ok ? "sent to" : "COULD NOT be queued for", s.name.c_str(),
                static_cast<int>(&s - slots_.data()), now_s_ - s.asked_s);
        if (ok) {
            ++sent;
            start_stream(s, r.gen);
        }
        else link_->close(s.conn, proto::kByeNoSnapshot, "the snapshot could not be sent");
    }
    std::string files;
    for (const auto& [p, n] : r.files) files += fmt("%s%s %zu B", files.empty() ? "" : ", ", p.c_str(), n);
    NXLOG_I(kTag, "server: world saved (snapshot %u: %s); sent to %d of %d joining players", r.id, files.c_str(), sent, waiting);
    if (console_save_)
        notes_.push_back(fmt("saved: %zu files, %zu bytes (%zu packed), %.2f s", r.files.size(), r.sizes.raw, r.body->size(), r.save_s));
    console_save_ = false;
    backups_.on_save_finished(true, "", r.sizes.raw, r.save_s);
}

bool Server::send_reliable(Slot& s, proto::Kind k, const std::vector<uint8_t>& body) {
    const bool ok = link_->send(s.conn, wl::Channel::Reliable, proto::frame(k, body.data(), body.size()));
    if (ok) ++s.reliable_tx;
    else NXLOG_W(kTag, "server: %s to %s could not be queued (%zu bytes)", proto::kind_info(static_cast<uint8_t>(k))->name, s.name.c_str(), body.size());
    return ok;
}

void Server::start_stream(Slot& s, uint32_t gen) {
    std::vector<proto::EntitySpawn> spawns;
    proto::WorldTime t;
    bool have_time = false;
    entities::current(&spawns, &t, &have_time);
    const int slot = static_cast<int>(&s - slots_.data());
    size_t players = 0;
    for (const proto::EntitySpawn& e : spawns) {
        // the player's own body's spawn goes too: the client takes only its look from it (its own avatar is its own)
        players += e.kind == proto::EntityKind::Player && e.key != slot;
        send_reliable(s, proto::Kind::EntitySpawn, proto::encode(e));
    }
    if (have_time) send_reliable(s, proto::Kind::WorldTime, proto::encode(t));
    proto::Place pl;
    if (const records::Record* r = records::find(s.uuid); r && r->has_pos) {
        pl.has = true;
        std::memcpy(pl.pos, r->pos, sizeof pl.pos);
        pl.heading = r->heading;
    }
    send_reliable(s, proto::Kind::Place, proto::encode(pl));
    const std::vector<proto::EntitySpawn> items = actions::current_items();
    for (const proto::EntitySpawn& e : items) send_reliable(s, proto::Kind::EntitySpawn, proto::encode(e));
    const records::Record* rec = records::find(s.uuid);
    if (rec && rec->has_bag) send_record(s, rec->bag, actions::record_version(static_cast<unsigned>(slot)), "join");
    const proto::CellDelta replay = dirty::replay();
    send_cells(s, replay);
    NXLOG_I(kTag, "server: %s (slot %d) also gets %zu ground items, %s and the replay of %zu cells changed since this server started",
            s.name.c_str(), slot, items.size(), rec && rec->has_bag ? "its bag record" : "no bag yet (its starter bag follows)", replay.rows.size());
    regions::stream(static_cast<unsigned>(slot), gen);   // P6a: its catch-up of the shared regions since its save's ask
    player_data::resend(static_cast<unsigned>(slot));    // and its own claims and friendships
    uint8_t photo_stage = 0;
    const std::vector<proto::Photo> photos = photo::catchup_for_current_stage(&photo_stage);   // H19: placed since its save's ask
    size_t photo_bytes = 0;
    for (const proto::Photo& ph : photos) {
        photo_bytes += ph.image.size();
        send_reliable(s, proto::Kind::Photo, proto::encode(ph));
    }
    if (!photos.empty())
        NXLOG_I(kTag, "photo: CATCHUP %zu island slots (%zu B) of stage %u to %s (slot %d)", photos.size(), photo_bytes,
                static_cast<unsigned>(photo_stage), s.name.c_str(), slot);
    s.streaming = true;
    s.sent.clear();
    s.full_s = 0;
    NXLOG_I(kTag, "server: stream to %s (slot %d) starts: %zu entities (%zu other players), time %s (daytime %.0f, day %u, weather %u); "
                  "place %s (%.1f %.1f %.1f heading %.2f)",
            s.name.c_str(), slot, spawns.size(), players, have_time ? "sent" : "not read yet", t.daytime, t.days, t.weather,
            pl.has ? "from its record" : "none (no record position: it stays where the boot puts it)", pl.pos[0], pl.pos[1], pl.pos[2], pl.heading);
}

namespace {
bool row_changed(const proto::EntityRow& a, const proto::EntityRow& b) {
    constexpr float kMoveUnits = 2.0f, kTurnRad = 0.02f;   // smaller changes wait for the next full refresh
    const float dx = a.pos[0] - b.pos[0], dy = a.pos[1] - b.pos[1], dz = a.pos[2] - b.pos[2];
    return dx * dx + dy * dy + dz * dz > kMoveUnits * kMoveUnits || std::fabs(a.heading - b.heading) > kTurnRad || a.motion != b.motion ||
           a.flags != b.flags || !(a.anim == b.anim);   // a pose, form or action change goes at once, not with the 1 s refresh
}
}  // namespace

void Server::send_cells(Slot& s, const proto::CellDelta& d) {
    for (size_t b = 0; b < d.rows.size(); b += kCellRowsPerMessage) {
        proto::CellDelta part;
        const size_t e = std::min(d.rows.size(), b + kCellRowsPerMessage);
        part.rows.assign(d.rows.begin() + static_cast<std::ptrdiff_t>(b), d.rows.begin() + static_cast<std::ptrdiff_t>(e));
        send_reliable(s, proto::Kind::CellDelta, proto::encode(part));
    }
}

void Server::send_record(Slot& s, const bag::Contents& b, uint32_t version, const char* why) {
    proto::PlayerRecord r;
    r.version = version;
    r.money = b.money;
    r.bag = b.slots;
    send_reliable(s, proto::Kind::PlayerRecord, proto::encode(r));
    NXLOG_I(kTag, "server: bag record version %u to %s (%s): %d stacks, money %u", version, s.name.c_str(), why, bag::used(b.slots), b.money);
}

void Server::on_intent(Slot& s, const uint8_t* body, size_t n) {
    proto::Intent in;
    std::string why;
    const int slot = static_cast<int>(&s - slots_.data());
    if (!proto::decode(body, n, &in, &why)) {
        NXLOG_I(kTag, "server: intent from %s (slot %d) refused: %s", s.name.c_str(), slot, why.c_str());
        return;
    }
    if (!s.streaming) {
        NXLOG_I(kTag, "server: intent %u %s from %s (slot %d) refused: its stream has not started", in.seq, proto::intent_name(in.type), s.name.c_str(), slot);
        return;
    }
    switch (in.type) {
        case proto::IntentType::Break:
        case proto::IntentType::BreakPart:
            NXLOG_I(kTag, "server: intent %u %s from %s (slot %d): w0 %llu cell (%d,%d,%d), x4 0x%llx", in.seq, proto::intent_name(in.type), s.name.c_str(), slot,
                    static_cast<unsigned long long>(in.regs[0] & 0xffffffff), static_cast<int>(static_cast<int32_t>(in.regs[1])),
                    static_cast<int>(static_cast<int32_t>(in.regs[2])), static_cast<int>(static_cast<int32_t>(in.regs[3])),
                    static_cast<unsigned long long>(in.regs[4]));
            break;
        case proto::IntentType::BreakDrop:
            NXLOG_I(kTag, "server: intent %u break-drop from %s (slot %d): item word 0x%x at (%.1f, %.1f, %.1f)", in.seq, s.name.c_str(), slot,
                    static_cast<unsigned>(in.slot[8] | (in.slot[9] << 8) | (in.slot[10] << 16) | (in.slot[11] << 24)), in.at[0], in.at[1], in.at[2]);
            break;
        case proto::IntentType::Place:
            NXLOG_I(kTag, "server: intent %u place from %s (slot %d): cell (%d,%d,%d) block 0x%x upper %u flag %u item 0x%x", in.seq, s.name.c_str(), slot,
                    in.cell[0], in.cell[1], in.cell[2], in.block, in.upper, in.flag, in.item);
            break;
        case proto::IntentType::Pickup:
            NXLOG_I(kTag, "server: intent %u pickup from %s (slot %d): ground item %u item 0x%x", in.seq, s.name.c_str(), slot, in.net, in.item);
            break;
        case proto::IntentType::Drop:
            NXLOG_I(kTag, "server: intent %u drop from %s (slot %d): bar slot %u item 0x%x x%u", in.seq, s.name.c_str(), slot, in.bar, in.item, in.count);
            break;
        case proto::IntentType::BagOrder:
            NXLOG_I(kTag, "server: intent %u bag-order from %s (slot %d): %zu slots, %d stacks", in.seq, s.name.c_str(), slot, in.bag.size(),
                    bag::used(in.bag));
            break;
        case proto::IntentType::AddPart:
            NXLOG_I(kTag, "server: intent %u add-part from %s (slot %d): part 0x%x at (%u,%u,%u) dir %u, %s descriptor, client item 0x%x", in.seq,
                    s.name.c_str(), slot, in.part_rec[0] | (in.part_rec[1] << 8), in.part_rec[2] | (in.part_rec[3] << 8),
                    in.part_rec[4] | (in.part_rec[5] << 8), in.part_rec[6] | (in.part_rec[7] << 8), in.part_rec[0xa],
                    in.has_desc ? "its" : "the default", in.item);
            break;
        case proto::IntentType::PickUpPart:
            NXLOG_I(kTag, "server: intent %u pick-up-part from %s (slot %d): part 0x%x anchored at (%d,%d,%d)", in.seq, s.name.c_str(), slot, in.block,
                    in.cell[0], in.cell[1], in.cell[2]);
            break;
        case proto::IntentType::Talk:
            NXLOG_I(kTag, "server: intent %u talk from %s (slot %d): resident %u (client actor id 0x%x)", in.seq, s.name.c_str(), slot, in.chara,
                    in.actor);
            return talks::push(static_cast<unsigned>(slot), in);
        case proto::IntentType::Follow:
            NXLOG_I(kTag, "server: intent %u follow from %s (slot %d): resident %u (client actor id 0x%x)", in.seq, s.name.c_str(), slot, in.chara,
                    in.actor);
            return followers::call(static_cast<unsigned>(slot), in.chara, in.actor);
        case proto::IntentType::Buy:
            NXLOG_I(kTag, "server: intent %u buy from %s (slot %d): entry %u x%u flag %u (screen player %u)", in.seq, s.name.c_str(), slot, in.menu[1],
                    in.menu[2], in.menu[3], in.menu[0]);
            break;
        case proto::IntentType::Claim:
            NXLOG_I(kTag, "server: intent %u claim from %s (slot %d): challenge %u", in.seq, s.name.c_str(), slot, in.menu[0]);
            break;
        case proto::IntentType::Container:
            NXLOG_I(kTag, "server: intent %u container from %s (slot %d): kind %u type %u id %u (bag kind %u), %d bag stacks, %zu container slots",
                    in.seq, s.name.c_str(), slot, in.menu[0], in.menu[1], in.menu[2], in.menu[3], bag::used(in.bag), in.slots.size());
            break;
        case proto::IntentType::BuildKit:
            NXLOG_I(kTag, "server: intent %u build kit from %s (slot %d): action %u at (%d,%d,%d), %d bag stacks sent", in.seq,
                    s.name.c_str(), slot, in.menu[0], in.cell[0], in.cell[1], in.cell[2], bag::used(in.bag));
            break;
        case proto::IntentType::Craft:
            NXLOG_I(kTag, "server: intent %u craft from %s (slot %d): recipe %u x%u", in.seq, s.name.c_str(), slot, in.menu[0], in.menu[1]);
            break;
        case proto::IntentType::StampExchange:
            NXLOG_I(kTag, "server: intent %u stamp-exchange from %s (slot %d)", in.seq, s.name.c_str(), slot);
            break;
    }
    actions::push(static_cast<unsigned>(slot), in);
}

std::string Server::place_resident(unsigned chara, unsigned slot) {
    if (slot >= slots_.size() || slots_[slot].state == Slot::Free) return "tpnpc: no player in slot " + std::to_string(slot);
    actions::place_resident(chara, slot, slots_[slot].heading);
    return fmt("tpnpc: resident %u goes in front of %s (slot %u, heading %.2f) on the next game frame", chara, slots_[slot].name.c_str(), slot,
               slots_[slot].heading);
}

std::string Server::place_player(unsigned slot, const float pos[3], float heading) {
    if (slot >= slots_.size() || slots_[slot].state != Slot::Connected || !slots_[slot].streaming)
        return "tp: no streaming player in slot " + std::to_string(slot);
    Slot& s = slots_[slot];
    proto::Place pl;
    pl.has = true;
    std::memcpy(pl.pos, pos, sizeof pl.pos);
    pl.heading = heading;
    s.placed = false;   // its positions are the old spot until the client says the new place holds
    const bool ok = send_reliable(s, proto::Kind::Place, proto::encode(pl));
    return fmt("tp: %s (slot %u) %s to %.1f %.1f %.1f heading %.2f", s.name.c_str(), slot, ok ? "gets a Place" : "could not be sent a Place", pos[0],
               pos[1], pos[2], heading);
}

void Server::on_answer(Slot& s, const uint8_t* body, size_t n) {
    proto::Answer a;
    std::string why;
    const int slot = static_cast<int>(&s - slots_.data());
    if (!proto::decode(body, n, &a, &why)) {
        NXLOG_I(kTag, "server: answer from %s (slot %d) refused: %s", s.name.c_str(), slot, why.c_str());
        return;
    }
    NXLOG_I(kTag, "server: answer from %s (slot %d): talk %u seq %u type %u index %u text 0x%x", s.name.c_str(), slot, a.talk, a.seq,
            static_cast<unsigned>(a.type), a.index, a.text_id);
    talks::answer(static_cast<unsigned>(slot), a);
}

void Server::stream() {
    world_deltas();
    game_deltas();
    entities::Out out;
    if (!entities::take(&out)) return;
    if (out.have_state) ++states_out_;
    for (const proto::EntitySpawn& e : out.spawns) {   // a body made with the game's random look: that look is the player's from now on
        if (e.kind != proto::EntityKind::Player || e.key >= kPlayerSlots || slots_[e.key].state == Slot::Free) continue;
        const records::Record* r = records::find(slots_[e.key].uuid);
        if (r && r->look.empty()) records::set_look(r->uuid, e.look, "the look its body got from the game");
    }
    for (Slot& s : slots_) {
        if (s.state != Slot::Connected || !s.streaming) continue;
        const int slot = static_cast<int>(&s - slots_.data());
        for (const proto::EntitySpawn& e : out.spawns) send_reliable(s, proto::Kind::EntitySpawn, proto::encode(e));   // own: its look
        for (const proto::EntityDespawn& d : out.despawns) {
            s.sent.erase((static_cast<uint32_t>(d.kind) << 16) | d.key);
            if (!(d.kind == proto::EntityKind::Player && d.key == slot)) send_reliable(s, proto::Kind::EntityDespawn, proto::encode(d));
        }
        if (out.time_changed) send_reliable(s, proto::Kind::WorldTime, proto::encode(out.time));
        if (!out.have_state) continue;
        const bool full = now_s_ - s.full_s >= 1.0;
        if (full) s.full_s = now_s_;
        std::vector<proto::EntityRow> rows;
        for (const proto::EntityRow& r : out.state.rows) {
            if (r.kind == proto::EntityKind::Player && r.key == slot) continue;
            const uint32_t key = (static_cast<uint32_t>(r.kind) << 16) | r.key;
            auto it = s.sent.find(key);
            if (!full && it != s.sent.end() && !row_changed(r, it->second)) continue;
            s.sent[key] = r;
            rows.push_back(r);
        }
        if (rows.empty()) continue;
        const size_t parts = (rows.size() + proto::kRowsPerPart - 1) / proto::kRowsPerPart;
        for (size_t p = 0; p < parts; ++p) {
            proto::EntityState st;
            st.seq = out.state.seq;
            st.tick = out.state.tick;
            st.part = static_cast<uint8_t>(p);
            st.parts = static_cast<uint8_t>(parts);
            const size_t b = p * proto::kRowsPerPart, e = std::min(rows.size(), b + proto::kRowsPerPart);
            st.rows.assign(rows.begin() + static_cast<std::ptrdiff_t>(b), rows.begin() + static_cast<std::ptrdiff_t>(e));
            const std::vector<uint8_t> body = proto::encode(st);
            if (link_->send(s.conn, wl::Channel::Unreliable, proto::frame(proto::Kind::EntityState, body.data(), body.size()))) {
                ++s.state_tx;
                s.state_bytes += body.size() + proto::kFrameHead;
                s.rows_tx += st.rows.size();
            }
            if (s.state_tx == 1) NXLOG_I(kTag, "server: first entity state to %s: seq %u, %zu rows, %zu bytes", s.name.c_str(), st.seq, st.rows.size(), body.size());
        }
    }
    if (now_s_ - stream_log_s_ < 1.0) return;
    stream_log_s_ = now_s_;
    for (Slot& s : slots_) {
        if (s.state != Slot::Connected || !s.streaming) continue;
        NXLOG_I(kTag, "server: stream to %s: %llu entity datagrams, %llu rows, %llu B in the last second (%llu reliable entity/time messages so far); "
                      "position from it: %llu in the last second (%llu in all, %llu stale), last %.0f ms ago at %.1f %.1f %.1f",
                s.name.c_str(), static_cast<unsigned long long>(s.state_tx), static_cast<unsigned long long>(s.rows_tx),
                static_cast<unsigned long long>(s.state_bytes), static_cast<unsigned long long>(s.reliable_tx),
                static_cast<unsigned long long>(s.pos_rx - s.pos_rx_logged), static_cast<unsigned long long>(s.pos_rx),
                static_cast<unsigned long long>(s.pos_stale), s.pos_last_s > 0 ? (now_s_ - s.pos_last_s) * 1000.0 : -1.0, s.pos[0], s.pos[1], s.pos[2]);
        s.state_tx = s.rows_tx = s.state_bytes = 0;
        s.pos_rx_logged = s.pos_rx;
    }
}

void Server::on_position(Slot& s, const uint8_t* body, size_t n) {
    proto::Position p;
    std::string why;
    if (!proto::decode(body, n, &p, &why)) {
        NXLOG_I(kTag, "server: position from %s refused: %s", s.name.c_str(), why.c_str());
        return;
    }
    if (s.pos_rx && p.seq <= s.pos_seq) {   // the link drops older datagrams already; a restarted client starts again at 1
        ++s.pos_stale;
        return;
    }
    if (s.travelling) {   // P7: an area travel runs: its positions name the old area or its own load; neither moves its body or record
        if (++s.travel_pos_dropped == 1 || s.travel_pos_dropped % 100 == 0)
            NXLOG_I(kTag, "server: %s is travelling: %llu positions dropped", s.name.c_str(), static_cast<unsigned long long>(s.travel_pos_dropped));
        s.pos_seq = p.seq;
        return;
    }
    const int slot = static_cast<int>(&s - slots_.data());
    if (!s.pos_rx) {
        s.pos_first_s = now_s_;
        NXLOG_I(kTag, "server: first position from %s (slot %d): seq %u at %.1f %.1f %.1f heading %.2f, %.1f s after its join", s.name.c_str(), slot,
                p.seq, p.pos[0], p.pos[1], p.pos[2], p.heading, now_s_ - s.since_s);
    }
    ++s.pos_rx;
    s.pos_seq = p.seq;
    s.pos_last_s = now_s_;
    s.pos_flags = p.flags;
    std::memcpy(s.pos, p.pos, sizeof s.pos);
    s.heading = p.heading;
    entities::report(static_cast<unsigned>(slot), p.anim, (p.flags & proto::kPosAirborne) != 0);   // its rows carry its own client's pose
    if (!(p.flags & proto::kPosPlaced)) {   // still the boot's spawn point: the record keeps the place the client is about to be put at
        if (++s.unplaced_rx == 1 || s.unplaced_rx % 100 == 0)
            NXLOG_I(kTag, "server: %s (slot %d) is not placed yet (%llu positions so far, now at %.1f %.1f %.1f): record and body wait", s.name.c_str(),
                    slot, static_cast<unsigned long long>(s.unplaced_rx), p.pos[0], p.pos[1], p.pos[2]);
        return;
    }
    if (s.absent) {
        s.absent = false;
        entities::seat(static_cast<unsigned>(slot), true);
        followers::seat(static_cast<unsigned>(slot), s.uuid, s.name);   // the restore gives its followers back
        NXLOG_I(kTag, "server: %s (slot %d) is back after %.1f s with no position: shown again at %.1f %.1f %.1f", s.name.c_str(), slot,
                now_s_ - s.absent_s, p.pos[0], p.pos[1], p.pos[2]);
    }
    if (!s.placed) {
        s.placed = true;
        NXLOG_I(kTag, "server: %s (slot %d) is placed at %.1f %.1f %.1f heading %.2f (after %llu unplaced positions, %.1f s after its join); its body "
                      "and record follow it now",
                s.name.c_str(), slot, p.pos[0], p.pos[1], p.pos[2], p.heading, static_cast<unsigned long long>(s.unplaced_rx), now_s_ - s.since_s);
    }
    if (s.have_last) {   // no check, a log line only (a prototype accepts every position)
        const float dx = p.pos[0] - s.last[0], dy = p.pos[1] - s.last[1], dz = p.pos[2] - s.last[2];
        const float d = std::sqrt(dx * dx + dy * dy + dz * dz);
        if (d > kJumpUnits && ++s.jumps <= 20)
            NXLOG_I(kTag, "server: %s (slot %d) moved %.0f units in one position (seq %u): %.1f %.1f %.1f -> %.1f %.1f %.1f (jump %llu)", s.name.c_str(),
                    slot, d, p.seq, s.last[0], s.last[1], s.last[2], p.pos[0], p.pos[1], p.pos[2], static_cast<unsigned long long>(s.jumps));
    }
    s.have_last = true;
    std::memcpy(s.last, p.pos, sizeof s.last);
    records::set_position(s.uuid, p.pos, p.heading);
    bodies::drive(static_cast<unsigned>(slot), p.pos, p.heading);
    executor::on_position(slot, p);
}

std::string Server::kick(const std::string& who) {
    if (!link_) return "the server is not running";
    const std::string want = text::lower_trim(who);
    if (want.empty()) return "usage: kick <name or UUID start>";
    Slot* hit = nullptr;
    int hits = 0;
    for (Slot& s : slots_) {
        if (s.state == Slot::Free) continue;
        if (text::lower(s.name) == want || text::lower(s.uuid).rfind(want, 0) == 0) {
            hit = &s;
            ++hits;
        }
    }
    if (!hits) return "no player named " + who;
    if (hits > 1) return "more than one player matches " + who + "; give more of the UUID";
    const int slot = static_cast<int>(hit - slots_.data());
    const std::string name = hit->name;
    NXLOG_I(kTag, "server: console kicks %s %s from slot %d (%s)", name.c_str(), short_uuid(hit->uuid).c_str(), slot,
            hit->state == Slot::Held ? "held: slot freed" : "connected");
    if (hit->state == Slot::Held) {
        free_slot(*hit, "kicked");
    } else {
        link_->close(hit->conn, proto::kByeKicked, "kicked by the server");
        free_slot(*hit, "kicked");   // no rejoin hold for a kick
    }
    return fmt("kicked %s (slot %d)", name.c_str(), slot);
}

std::string Server::save() {
    records::flush(now_s_, true, "console save");
    player_data::flush(now_s_, true, "console save");
    console_save_ = true;
    snapshot::ask("console save");
    return snapshot::busy() ? "saving the world (the result follows)" : "save asked";
}

std::string Server::backup() {
    backups_.request_manual_backup();
    records::flush(now_s_, true, "console backup");
    player_data::flush(now_s_, true, "console backup");
    snapshot::ask("console backup");
    return "saving the world before backup (the result follows)";
}

void Server::begin_stop() {
    if (stop_saving_) return;
    stop_saving_ = true;
    stop_asked_s_ = now_s_;
    records::flush(now_s_, true, "server stop");
    player_data::flush(now_s_, true, "server stop");
    snapshot::ask("server stop");
    NXLOG_I(kTag, "server: stop asked: the world is saved first (the cells players changed live in it), at most %.0f s", kStopSaveSeconds);
}

bool Server::stop_ready() const {
    if (!stop_saving_ || stop_saved_) return true;
    if (now_s_ - stop_asked_s_ < kStopSaveSeconds) return false;
    NXLOG_W(kTag, "server: the world save asked for the stop did not finish within %.0f s; stopping without it", kStopSaveSeconds);
    return true;
}

std::vector<std::string> Server::take_notes() {
    std::vector<std::string> v;
    v.swap(notes_);
    std::vector<std::string> b = backups_.take_notes();
    v.insert(v.end(), std::make_move_iterator(b.begin()), std::make_move_iterator(b.end()));
    return v;
}

void Server::stop(uint16_t code, const std::string& text) {
    if (!link_) return;
    NXLOG_I(kTag, "server: stopping (%s): %d players told", text.c_str(), players());
    link_->stop(code, text);
    for (const wl::Event& e : link_->poll())
        if (e.kind == wl::Event::Disconnected) on_disconnected(e);
    records::flush(now_s_, true, "server stop");
    backups_.stop();
    link_.reset();
}

std::vector<std::string> Server::list_lines() const {
    std::vector<std::string> v;
    v.push_back(fmt("%d of %d players", players(), cap_));
    for (int i = 0; i < kPlayerSlots; ++i) {
        const Slot& s = slots_[i];
        const int slot = i;
        if (s.state == Slot::Free) {
            v.push_back(fmt("  slot %d: free", slot));
        } else if (s.state == Slot::Held) {
            v.push_back(fmt("  slot %d: held for %s %s (dropped %.0f s ago, freed in %.0f s)", slot, s.name.c_str(), s.uuid.c_str(),
                            now_s_ - s.since_s, kHoldSeconds - (now_s_ - s.since_s)));
        } else {
            v.push_back(fmt("  slot %d: %s %s from %s, %.0f s", slot, s.name.c_str(), s.uuid.c_str(), s.peer.c_str(), now_s_ - s.since_s));
        }
    }
    return v;
}

std::vector<std::string> Server::status_lines() const {
    std::vector<std::string> v;
    uint64_t tx = 0, rx = 0;
    std::vector<std::string> rows;
    for (int i = 0; i < kPlayerSlots; ++i) {
        const Slot& s = slots_[i];
        wl::Stats st;
        if (s.state != Slot::Connected || !link_ || !link_->stats(s.conn, &st)) continue;
        tx += st.tx_bps;
        rx += st.rx_bps;
        rows.push_back(fmt("  slot %d %s: rtt %.1f ms (min %.1f, var %.1f), up %llu B/s, down %llu B/s, resent %llu, queued %zu B, idle %.0f ms",
                           i, s.name.c_str(), st.rtt_ms, st.rtt_min_ms, st.rtt_var_ms,
                           static_cast<unsigned long long>(st.tx_bps), static_cast<unsigned long long>(st.rx_bps),
                           static_cast<unsigned long long>(st.resent), st.queued_bytes, st.idle_ms));
    }
    v.push_back(fmt("session %08x, up %.0f s, port %u, tick %.1f/s (%llu ticks), players %d/%d, sending %llu B/s, receiving %llu B/s", session_,
                    now_s_ - started_s_, link_ ? static_cast<unsigned>(link_->local_port()) : 0u, tick_hz_,
                    static_cast<unsigned long long>(ticks_), players(), cap_, static_cast<unsigned long long>(tx),
                    static_cast<unsigned long long>(rx)));
    v.insert(v.end(), rows.begin(), rows.end());
    for (const std::string& l : talks::status_lines()) v.push_back("  " + l);
    return v;
}

}  // namespace nxrt::games::pkp::world::server
