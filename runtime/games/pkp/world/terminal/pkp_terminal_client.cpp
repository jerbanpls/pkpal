// SPDX-License-Identifier: GPL-3.0-or-later
// Clean-room terminal client session layer (pkp_terminal_client.h).
#include "world/terminal/pkp_terminal_client.h"

#include <chrono>
#include <cstdio>
#include <fstream>
#include <thread>

#include "core/pkp_save_files.h"
#include "core/pkp_save_uuid.h"
#include "nxrt/build_id.h"
#include "nxrt/entropy.h"
#include "nxrt/file_write.h"
#include "nxrt/log.h"
#include "nxrt/play.h"
#include "nxrt/text.h"
#include "world/client/pkp_world_apply.h"
#include "world/client/pkp_world_moments.h"
#include "world/client/pkp_world_own_player.h"
#include "world/client/pkp_world_replica.h"
#include "world/client/pkp_world_shared.h"
#include "world/shared/pkp_world_title.h"
#include "world/terminal/pkp_terminal_hud.h"
#include "world/terminal/pkp_terminal_input.h"
#include "world/terminal/pkp_terminal_talk.h"
#include "world/terminal/pkp_terminal_travel.h"

namespace nxrt::games::pkp::world::terminal {
namespace {

namespace wl = nxrt::world_link;
namespace wc = nxrt::games::pkp::world::client;
using proto::kTag;

constexpr int kPumpMs = 5;
constexpr double kWaitLogSeconds = 5.0;
constexpr double kPositionHz = 30.0;

double now() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

constexpr const char* kIdentityFile = "world_identity.ini";

std::string identity_file_path() { return save_files::u8(save_files::save_dir() / kIdentityFile); }

bool load_local_identity(std::string* uuid, std::string* name) {
    std::ifstream in(save_files::save_dir() / kIdentityFile);
    if (!in) return false;
    std::string u, n, line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.rfind("uuid=", 0) == 0) u = line.substr(5);
        else if (line.rfind("name=", 0) == 0) n = line.substr(5);
    }
    if (!proto::valid_uuid(u)) return false;
    *uuid = std::move(u);
    *name = n.empty() ? std::string("Player") : std::move(n);
    return true;
}

void save_local_identity(const std::string& uuid, const std::string& name) {
    if (!proto::valid_uuid(uuid)) return;
    std::string err;
    const std::string body = "uuid=" + uuid + "\nname=" + (name.empty() ? std::string("Player") : name) + "\n";
    if (!nxrt::write_file_atomic(identity_file_path(), body, &err))
        NXLOG_W(kTag, "terminal: could not persist %s (%s)", identity_file_path().c_str(), err.c_str());
}

void identity(std::string* uuid, std::string* name, bool* from_s00) {
    // Check world_identity.ini first: a clean client with no pre-existing S00 creates a fresh S00/SYDAT.BIN
    // during its first boot (with a game-generated UUID), so world_identity.ini must take precedence on reconnects.
    std::string why;
    if (load_local_identity(uuid, name)) {
        *from_s00 = false;
        NXLOG_I(kTag, "terminal: player UUID %s, name '%s' (from %s)", uuid->c_str(), name->c_str(), kIdentityFile);
    } else if (save_identity(uuid, name, &why)) {
        *from_s00 = true;
        NXLOG_I(kTag, "terminal: player UUID %s, name '%s' (from local S00)", uuid->c_str(), name->c_str());
    } else {
        *from_s00 = false;
        uint8_t b[16];
        entropy::fill(b, sizeof b);
        char hex[33];
        for (int i = 0; i < 16; ++i) std::snprintf(hex + 2 * i, 3, "%02x", b[i]);
        *uuid = hex;
        if (name->empty()) *name = "Player";
        save_local_identity(*uuid, *name);
        NXLOG_I(kTag, "terminal: no local S00 (%s); generated persistent client UUID %s, name '%s' in %s",
                why.c_str(), uuid->c_str(), name->c_str(), kIdentityFile);
    }
    // Port the in-game character name from the active single-player save's CMNDAT.BIN (m_PlayerName) when available,
    // since S00/SYDAT.BIN holds the default profile nickname ("Player") rather than the player's character name.
    std::string char_name, name_why;
    if (save_character_name(&char_name, &name_why) && !char_name.empty()) {
        NXLOG_I(kTag, "terminal: ported character name '%s' from single-player CMNDAT (was '%s')",
                char_name.c_str(), name->c_str());
        *name = std::move(char_name);
    }
}

}  // namespace

void TerminalClient::connect() {
    proto::Hello h = proto::local_hello(main_base_);
    identity(&h.uuid, &h.name, &from_s00_);
    uuid_ = h.uuid;
    h.password = cfg_.password;
    std::string why;
    if (save_look(&h.look, &why))
        NXLOG_I(kTag, "terminal: look %s goes with hello", text::hex_head(h.look, h.look.size()).c_str());
    else
        NXLOG_I(kTag, "terminal: no local look (%s); server keeps its record", why.c_str());
    NXLOG_I(kTag, "terminal: hello: protocol %u, runtime %s (binary %s), main %s, sites %s, password %s", static_cast<unsigned>(h.protocol),
            h.runtime_build.c_str(), nxrt::runtime_build_id().c_str(), h.main_build.c_str(), h.sites.c_str(),
            h.password.empty() ? "none" : "given");
    const bool via_relay = !cfg_.relay_address.empty() && !cfg_.server_id.empty();
    if (!via_relay && cfg_.address.empty()) return end("recompia-world requires --connect HOST[:PORT] or relay settings");
    wl::Options o;
    o.log_tag = "wlink";
    o.port = cfg_.default_port;
    o.relay_address = cfg_.relay_address;
    o.relay_id = cfg_.server_id;
    const std::string target = via_relay ? (cfg_.relay_address + " / " + cfg_.server_id) : cfg_.address;
    std::string err;
    link_ = wl::Endpoint::connect(cfg_.address, proto::encode(h), o, &err);
    if (!link_) return end("cannot connect to '" + target + "': " + err);
    const std::vector<wl::ConnId> c = link_->conns();
    conn_ = c.empty() ? 0 : c.front();
    state_ = State::Connecting;
    connect_s_ = now_s_;
    NXLOG_I(kTag, "terminal: connecting to %s", target.c_str());
}

void TerminalClient::end(const std::string& why) {
    if (state_ == State::Ended) return;
    NXLOG_W(kTag, "terminal: session ended (%s); quitting (terminal client has no solo mode)", why.c_str());
    state_ = State::Ended;
    play::request_quit("recompia-world: session ended");
}

void TerminalClient::on_message(const wl::Event& e) {
    const proto::KindInfo* k = nullptr;
    const uint8_t* body = nullptr;
    size_t n = 0;
    std::string why;
    if (!proto::parse(e.data, e.channel, &k, &body, &n, &why)) {
        NXLOG_I(kTag, "terminal: message refused: %s", why.c_str());
        return;
    }
    if (k->kind == proto::Kind::Snapshot) {
        if (snapshot_served_ || have_snapshot_) {
            NXLOG_I(kTag, "terminal: duplicate snapshot (%zu B) ignored", n);
            return;
        }
        proto::Snapshot s;
        proto::SnapshotSizes sz;
        if (!proto::decode(body, n, &s, &sz, &why)) {
            link_->close(conn_, proto::kByeBadSnapshot, "snapshot decode failed: " + why);
            return end("server snapshot did not decode (" + why + ")");
        }
        NXLOG_I(kTag, "terminal: snapshot %u (tick %u) in %.2f s: %zu B -> %zu B (%zu files, %.1f ms)",
                s.id, s.tick, now_s_ - joined_s_, n, sz.raw, s.files.size(), sz.ms);
        snapshot_ = std::move(s);
        snapshot_sizes_ = sz;
        have_snapshot_ = true;
        return;
    }
    switch (k->kind) {
        case proto::Kind::EntitySpawn: {
            proto::EntitySpawn s;
            if (!proto::decode(body, n, &s, &why)) break;
            ++rx_spawns_;
            if (s.kind == proto::EntityKind::Player && s.key == welcome_.slot) {
                wc::own_player::on_look(s.look);
                return;
            }
            if (s.kind == proto::EntityKind::Item) return wc::apply::on_item_spawn(s);
            wc::replica::on_spawn(s);
            return;
        }
        case proto::Kind::EntityDespawn: {
            proto::EntityDespawn d;
            if (!proto::decode(body, n, &d, &why)) break;
            ++rx_despawns_;
            if (d.kind == proto::EntityKind::Item) return wc::apply::on_item_despawn(d.key);
            wc::replica::on_despawn(d);
            return;
        }
        case proto::Kind::EntityState: {
            proto::EntityState s;
            if (!proto::decode(body, n, &s, &why)) break;
            ++rx_states_;
            rx_rows_ += s.rows.size();
            rx_state_bytes_ += n;
            wc::replica::on_state(s, now());
            return;
        }
        case proto::Kind::WorldTime: {
            proto::WorldTime t;
            if (!proto::decode(body, n, &t, &why)) break;
            ++rx_times_;
            if (rx_times_ <= 3)
                NXLOG_I(kTag, "terminal: world time %.1f s, day %u, weather %u", t.daytime, t.days, t.weather);
            wc::replica::on_time(t);
            return;
        }
        case proto::Kind::CellDelta: {
            proto::CellDelta d;
            if (!proto::decode(body, n, &d, &why)) break;
            ++rx_cells_;
            wc::apply::on_cells(d);
            return;
        }
        case proto::Kind::PlayerRecord: {
            proto::PlayerRecord r;
            if (!proto::decode(body, n, &r, &why)) break;
            wc::apply::on_record(r);
            return;
        }
        case proto::Kind::FieldDelta: {
            proto::FieldDelta d;
            if (!proto::decode(body, n, &d, &why)) break;
            wc::shared::on_fields(std::move(d));
            return;
        }
        case proto::Kind::PlayerData: {
            proto::PlayerData p;
            if (!proto::decode(body, n, &p, &why)) break;
            wc::shared::on_player_data(std::move(p));
            return;
        }
        case proto::Kind::Place: {
            proto::Place p;
            if (!proto::decode(body, n, &p, &why)) break;
            wc::own_player::on_place(p);
            return;
        }
        case proto::Kind::Moment: {
            proto::Moment m;
            if (!proto::decode(body, n, &m, &why)) break;
            wc::moments::on_moment(m);
            return;
        }
        case proto::Kind::Refusal: {
            proto::Refusal f;
            if (!proto::decode(body, n, &f, &why)) break;
            NXLOG_I(kTag, "terminal: server refused %u (%s): %s", f.seq, proto::intent_name(f.type), f.why.c_str());
            return;
        }
        case proto::Kind::Prompt: {
            proto::Prompt pr;
            if (!proto::decode(body, n, &pr, &why)) break;
            hud::on_prompt(pr);
            return;
        }
        case proto::Kind::Cue: {
            proto::Cue cue;
            if (!proto::decode(body, n, &cue, &why)) break;
            hud::on_cue(cue);
            return;
        }
        case proto::Kind::Present: {
            proto::Present pr;
            if (!proto::decode(body, n, &pr, &why)) break;
            talk::on_present(pr);
            return;
        }
        case proto::Kind::Travel: {
            proto::Travel tr;
            if (!proto::decode(body, n, &tr, &why)) break;
            travel::on_message(tr);
            return;
        }
        case proto::Kind::Photo: {
            proto::Photo ph;
            if (!proto::decode(body, n, &ph, &why)) break;
            wc::apply::on_photo(std::move(ph));
            return;
        }
        default:
            ++unhandled_;
            unhandled_last_ = k->name;
            return;
    }
    if (++bad_ <= 10)
        NXLOG_W(kTag, "terminal: %s decode failed (%s), %zu B", k->name, why.c_str(), n);
}

void TerminalClient::pump(double now_s) {
    now_s_ = now_s;
    if (state_ == State::Idle) connect();
    if (!link_ || state_ == State::Ended) return;
    for (const wl::Event& e : link_->poll()) {
        if (e.kind == wl::Event::Connected) {
            std::string why;
            if (!proto::decode(e.data, &welcome_, &why)) {
                link_->close(e.conn, proto::kRefuseBadHello, "bad welcome");
                end("server welcome did not parse (" + why + ")");
                continue;
            }
            state_ = State::Joined;
            member_.store(welcome_.slot, std::memory_order_release);
            joined_s_ = rtt_log_s_ = now_s;
            const std::string resolved = welcome_.name.empty() ? std::string("Player") : welcome_.name;
            world::title::set_identity(uuid_, resolved);
            if (!from_s00_) save_local_identity(uuid_, resolved);
            NXLOG_I(kTag, "terminal: joined session %08x as slot %u '%s' (known=%u; %u/%u players, server tick %u/s) in %.2f s",
                    welcome_.session, welcome_.slot, resolved.c_str(), (welcome_.flags & proto::kWelcomeKnown) ? 1u : 0u,
                    welcome_.players, welcome_.max_players, welcome_.tick_hz, now_s - connect_s_);
        } else if (e.kind == wl::Event::Disconnected) {
            const bool refused = e.reason == wl::Reason::Refused;
            NXLOG_I(kTag, "terminal: %s: %s (code 0x%x %s): %s", refused ? "refused" : "disconnected", wl::reason_name(e.reason),
                    static_cast<unsigned>(e.code), proto::code_name(e.code), e.text.c_str());
            if (e.code == proto::kByeKicked) end("kicked by the server");
            else end((refused ? "refused: " : state_ == State::Joined ? "connection lost: " : "could not join: ") + e.text);
        } else if (e.kind == wl::Event::Message) {
            on_message(e);
        }
    }
}

bool TerminalClient::await_snapshot(double timeout_s, proto::Snapshot* out, std::string* why) {
    std::lock_guard<std::mutex> lk(mu_);
    const double t0 = now();
    double log_s = t0;
    NXLOG_I(kTag, "terminal: boot save mount waiting up to %.0f s for server snapshot", timeout_s);
    for (;;) {
        const double t = now();
        pump(t);
        if (have_snapshot_) {
            *out = std::move(snapshot_);
            snapshot_ = {};
            have_snapshot_ = false;
            snapshot_served_ = true;
            NXLOG_I(kTag, "terminal: snapshot served to boot load in %.2f s (%zu files, %zu B)", t - t0, out->files.size(), snapshot_sizes_.raw);
            return true;
        }
        if (state_ == State::Ended) {
            *why = "session ended before snapshot arrived";
            return false;
        }
        if (t - t0 > timeout_s) {
            *why = "no snapshot from server within " + std::to_string(static_cast<int>(timeout_s)) + " s";
            if (link_) link_->close(conn_, proto::kByeNoSnapshot, "no snapshot came");
            end(*why);
            return false;
        }
        if (t - log_s >= kWaitLogSeconds) {
            log_s = t;
            NXLOG_I(kTag, "terminal: still waiting for snapshot (%.0f s; %s)", t - t0,
                    state_ == State::Joined ? "joined, awaiting save" : "connecting");
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(kPumpMs));
    }
}

void TerminalClient::send_position(double now_s) {
    if (travel::holding()) return;
    if (now_s - pos_s_ < 1.0 / kPositionHz) return;
    proto::Position p;
    bool air = false;
    if (!wc::replica::own_position(p.pos, &p.heading, &air, &p.anim)) return;
    pos_s_ = now_s;
    p.seq = ++pos_seq_;
    p.flags = static_cast<uint8_t>((wc::own_player::placed() ? proto::kPosPlaced : 0) | (air ? proto::kPosAirborne : 0));
    if (input::camera_ray(p.cam_pos, p.cam_dir)) p.flags |= proto::kPosHasRay;
    if ((p.flags & proto::kPosPlaced) && !placed_sent_) {
        placed_sent_ = true;
        NXLOG_I(kTag, "terminal: first placed position %u: (%.1f, %.1f, %.1f)", p.seq, p.pos[0], p.pos[1], p.pos[2]);
    }
    const std::vector<uint8_t> body = proto::encode(p);
    if (!link_->send(conn_, wl::Channel::Unreliable, proto::frame(proto::Kind::Position, body.data(), body.size()))) {
        if (++pos_fail_ <= 5) NXLOG_W(kTag, "terminal: position %u send failed", p.seq);
        return;
    }
    ++pos_tx_;
}

void TerminalClient::send_replies() {
    for (const proto::RawInput& ri : input::take_inputs()) {
        const std::vector<uint8_t> body = proto::encode(ri);
        link_->send(conn_, wl::Channel::Reliable, proto::frame(proto::Kind::RawInput, body.data(), body.size()));
    }
    for (const proto::Intent& in : input::take_intents()) {
        const std::vector<uint8_t> body = proto::encode(in);
        link_->send(conn_, wl::Channel::Reliable, proto::frame(proto::Kind::Intent, body.data(), body.size()));
    }
    for (const proto::Answer& ans : talk::take_answers()) {
        const std::vector<uint8_t> body = proto::encode(ans);
        link_->send(conn_, wl::Channel::Reliable, proto::frame(proto::Kind::Answer, body.data(), body.size()));
    }
    for (const proto::Travel& tr : travel::take_outgoing()) {
        const std::vector<uint8_t> body = proto::encode(tr);
        link_->send(conn_, wl::Channel::Reliable, proto::frame(proto::Kind::Travel, body.data(), body.size()));
    }
}

void TerminalClient::frame(double now_s) {
    std::unique_lock<std::mutex> lk(mu_, std::try_to_lock);
    if (!lk.owns_lock()) return;
    pump(now_s);
    if (state_ != State::Joined) return;
    if (unhandled_ != unhandled_logged_) {
        NXLOG_I(kTag, "terminal: %llu unhandled messages (last: %s)",
                static_cast<unsigned long long>(unhandled_ - unhandled_logged_), unhandled_last_.c_str());
        unhandled_logged_ = unhandled_;
    }
    send_position(now_s);
    send_replies();
    if (now_s - rtt_log_s_ < 1.0) return;
    rtt_log_s_ = now_s;
    NXLOG_I(kTag, "terminal: 1s: %llu states (%llu rows, %llu B), %llu spawns, %llu despawns, %llu times; %llu pos out (%u total)",
            static_cast<unsigned long long>(rx_states_ - rx_states_log_), static_cast<unsigned long long>(rx_rows_ - rx_rows_log_),
            static_cast<unsigned long long>(rx_state_bytes_ - rx_state_bytes_log_), static_cast<unsigned long long>(rx_spawns_ - rx_spawns_log_),
            static_cast<unsigned long long>(rx_despawns_ - rx_despawns_log_), static_cast<unsigned long long>(rx_times_ - rx_times_log_),
            static_cast<unsigned long long>(pos_tx_ - pos_tx_log_), pos_seq_);
    rx_states_log_ = rx_states_;
    rx_rows_log_ = rx_rows_;
    rx_state_bytes_log_ = rx_state_bytes_;
    rx_spawns_log_ = rx_spawns_;
    rx_despawns_log_ = rx_despawns_;
    rx_times_log_ = rx_times_;
    pos_tx_log_ = pos_tx_;
}

void TerminalClient::stop() {
    std::lock_guard<std::mutex> lk(mu_);
    if (!link_) return;
    if (state_ == State::Joined || state_ == State::Connecting) NXLOG_I(kTag, "terminal: closing session");
    link_->stop(proto::kByeClientQuit, "player closed recompia-world");
    link_.reset();
    state_ = State::Ended;
}

}  // namespace nxrt::games::pkp::world::terminal
