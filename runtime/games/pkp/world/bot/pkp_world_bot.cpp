// SPDX-License-Identifier: GPL-3.0-or-later
// World server bot client (modding-docs world-server/P3-NOTES.md): a small headless program, no game and no GPU, that speaks the world
// protocol (world/proto) as a player would. It joins with its own UUID, name and look, takes the snapshot and the streams (counted and
// thrown away; other players' positions are kept for the log), and sends its own position kHz times a second along a scripted path
// near its start (a circle or a back-and-forth line at walking speed). It answers the server's Place like a client: its path continues
// Commands (one per line, from a file it follows, like the server rig's console): join, leave (a clean
// quit), drop (the connection ends without the player's goodbye: the server holds the slot), rejoin (leave + join), still, walk, quit.
// Talk: talk chara (a talk intent for that resident); the server's Presents are logged and answered after `answerdelay s` (default 1):
// a message with an advance, a choice list with the next index of `choose i [i ...]` (none left: 0); `answers off` stops answering
// (the server's deadlines answer), `answers on`. Menu/travel: buy, claim, container, peek, travel <stage>, vote yes|no|none.
// Legacy break/pickup/place leaf-intent commands were removed in M7 (malformed-intent fuzz probes remain).
// For person-run and scripted tests only (the person-run test kit, PLAN 11 P8); in no release.
//
//   pkp_world_bot --server 127.0.0.1:47620 --name Bot1 --builds <server log> [--uuid <32 hex>] [--look <24 hex, or 44 on 3.0.0>] [--center x,y,z]
//                 [--path circle|line] [--radius 200] [--speed 300] [--cmds <file>] [--log <file>] [--no-join]
//
// The builds (runtime, main, sites) must be the server's exactly (PLAN 3.1); --builds reads them from the server's log line
// "server: build runtime R, main M, sites S", or --runtime / --main / --sites give them.
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <memory>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "core/pkp_layout.h"
#include "nxrt/log.h"
#include "nxrt/world_link.h"
#include "world/bot/pkp_world_bot_intents.h"
#include "world/bot/pkp_world_bot_travel.h"
#include "world/bot/pkp_world_bot_view.h"
#include "world/proto/pkp_world_proto.h"

namespace wl = nxrt::world_link;
namespace proto = nxrt::games::pkp::world::proto;
namespace intents = nxrt::games::pkp::world::bot::intents;
namespace layout = nxrt::games::pkp::layout;
using nxrt::games::pkp::world::bot::Traveller;
using nxrt::games::pkp::world::bot::View;

namespace {

constexpr const char* kTag = "bot";
constexpr double kHz = 20.0;
// Looks seen in the rig's save (m_CharacterCreate records): one is picked by the name when --look is not given.
constexpr const char* kLooks[] = {"01081c141e1e003e15000000", "010800140606052d15000000", "00051203040a0b1e0d000000", "01091a01021e012d16000000"};

double now_s() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

uint64_t fnv(const std::string& s) {
    uint64_t h = 1469598103934665603ull;
    for (unsigned char c : s) h = (h ^ c) * 1099511628211ull;
    return h;
}

std::vector<uint8_t> unhex(const std::string& s) {
    std::vector<uint8_t> b;
    for (size_t i = 0; i + 1 < s.size(); i += 2) b.push_back(static_cast<uint8_t>(std::strtoul(s.substr(i, 2).c_str(), nullptr, 16)));
    return b;
}

struct Args {
    std::string server = "127.0.0.1:47620", relay, server_id, name = "Bot", uuid, look, builds, runtime, main, sites, path = "circle", cmds, log = "bot.log";
    float center[3] = {-1850.f, 3800.f, 8250.f};
    float radius = 200.f, speed = 300.f;
    bool join = true;
    bool fuzz = false;
};

bool read_builds(const std::string& log, Args* a) {
    std::ifstream f(log);
    std::string line;
    const std::string key = "server: build runtime ";
    while (std::getline(f, line)) {
        const size_t at = line.find(key);
        if (at == std::string::npos) continue;
        char r[160] = {}, m[160] = {}, s[64] = {};
        if (std::sscanf(line.c_str() + at + key.size(), "%159[^,], main %159[^,], sites %63s", r, m, s) == 3) {
            a->runtime = r;
            a->main = m;
            a->sites = s;
        }
    }
    return !a->runtime.empty();
}

class Bot {
public:
    explicit Bot(const Args& a) : a_(a), view_(a.name), travel_(a.name) {}

    // P7: `travel <stage>` asks for a move; `vote yes|no|none` sets the answer to the next Asks.
    void travel(uint8_t stage) { send_travel(travel_.request(stage)); }
    void dream_enter(uint32_t seed, uint16_t theme, uint8_t themed) { send_travel(travel_.dream_enter(seed, theme, themed)); }
    void dream_leave() { send_travel(travel_.dream_leave()); }
    void vote(proto::TravelVote v) { travel_.policy(v); }
    bool joined() const { return joined_; }
    bool placed() const { return have_place_; }

    // P8 bad-intent fuzzer: sends malformed frames, short bodies, unknown types, and out-of-range ids/cells.
    // The server must refuse every case with a logged reason and never crash.
    void fuzz() {
        if (!link_ || !joined_) {
            NXLOG_W(kTag, "%s: fuzz not sent: not joined", a_.name.c_str());
            return;
        }
        auto raw = [&](const char* label, const std::vector<uint8_t>& wire) {
            const bool ok = link_->send(conn_, wl::Channel::Reliable, wire);
            NXLOG_I(kTag, "%s: fuzz [%s] (%zu B) %s", a_.name.c_str(), label, wire.size(), ok ? "sent" : "FAILED");
        };
        auto framed = [&](const char* label, proto::Kind k, const std::vector<uint8_t>& body) {
            raw(label, proto::frame(k, body.data(), body.size()));
        };
        // 1. Unknown frame kind and wrong schema version
        raw("unknown-kind-0xfe", {0xfe, 0x01, 0x00, 0x00});
        raw("bad-schema-ver-intent", {static_cast<uint8_t>(proto::Kind::Intent), 0xff, 0x01, 0x02, 0x03, 0x04});
        // 2. Empty / truncated Intent bodies
        framed("intent-empty", proto::Kind::Intent, {});
        framed("intent-1b", proto::Kind::Intent, {0x01});
        framed("intent-4b", proto::Kind::Intent, {0x01, 0x00, 0x00, 0x00});
        framed("intent-8b", proto::Kind::Intent, {0x01, 0x00, 0x00, 0x00, 0x01, 0x02, 0x03, 0x04});
        // 3. Unknown IntentType values (seq=9001/9002 + bad type byte)
        framed("intent-type-0x00", proto::Kind::Intent, {0x29, 0x23, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00});
        framed("intent-type-0xff", proto::Kind::Intent, {0x2a, 0x23, 0x00, 0x00, 0xff, 0x00, 0x00, 0x00});
        // 4. Out-of-range Break / Place / AddPart / PickUpPart / Pickup / Drop / Talk / Buy / Claim / Container / BuildKit
        send_intent(intents::break_cell(99, -9999, -9999, -9999, {}));
        send_intent(intents::break_cell(99, 32000, 32000, 32000, {}));
        send_intent(intents::place(99, 32000, 32000, 32000, 0xffff, 0xffffffffu));
        send_intent(intents::add_part(-9999, -9999, -9999, 0xffff, 0xff, true));
        send_intent(intents::pick_up_part(32000, 32000, 32000, 0xffff));
        send_intent(intents::pickup(0xffff, 0xffffffffu));
        send_intent(intents::drop(255, 255));
        send_intent(intents::talk(0xffff));
        send_intent(intents::menu(proto::IntentType::Buy, {99, 0xffffffffu, 255, 99}));
        send_intent(intents::menu(proto::IntentType::Claim, {0xffffffffu, 0, 0, 0}));
        {
            intents::Built b;
            b.in.type = proto::IntentType::Container;
            b.in.menu[0] = 999;
            b.in.menu[1] = 999;
            b.in.menu[2] = 0xffffffffu;
            b.what = "fuzz container (empty bag, bad id)";
            send_intent(std::move(b));
        }
        send_intent(intents::build_kit(32000, 32000, 32000, static_cast<proto::BuildAction>(99)));
        // 5. Malformed Travel and Answer frames
        framed("travel-empty", proto::Kind::Travel, {});
        framed("travel-2b", proto::Kind::Travel, {0x01, 0x00});
        travel(0xff);
        framed("answer-empty", proto::Kind::Answer, {});
        framed("answer-bad-talk", proto::Kind::Answer, {0xff, 0xff, 0xff, 0xff, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00});
        NXLOG_I(kTag, "%s: fuzz suite sent (25 cases)", a_.name.c_str());
    }

    void join() {
        if (link_) return;
        proto::Hello h;
        h.runtime_build = a_.runtime;
        h.main_build = a_.main;
        h.sites = a_.sites;
        h.uuid = a_.uuid;
        h.name = a_.name;
        h.look = unhex(a_.look);
        namespace L = layout;
        if (h.look.size() == L::kLookBaseParts + L::kLookColours)   // a 2.0.1a look: 3.0.0's added bytes go in as 0
            h.look.insert(h.look.begin() + L::kLookBaseParts, L::kLookNewParts, uint8_t{0});
        wl::Options o;
        o.log_tag = "wlink";
        o.port = 47620;
        o.max_queued_bytes = size_t{1} << 20;   // a bot sends only positions
        o.relay_address = a_.relay;
        o.relay_id = a_.server_id;
        std::string err;
        link_ = wl::Endpoint::connect(a_.server, proto::encode(h), o, &err);
        if (!link_) {
            NXLOG_E(kTag, "%s: cannot connect to %s: %s", a_.name.c_str(), a_.server.c_str(), err.c_str());
            return;
        }
        const auto c = link_->conns();
        conn_ = c.empty() ? 0 : c.front();
        joined_ = placed_ = false;
        have_place_ = false;
        seq_ = 0;
        join_s_ = now_s();
        ++joins_;
        NXLOG_I(kTag, "%s (UUID %s, look %s): join %u to %s", a_.name.c_str(), a_.uuid.c_str(), a_.look.c_str(), joins_, a_.server.c_str());
    }

    // clean: the player's goodbye (the server frees the slot); else the transport's own (the server holds the slot for a rejoin)
    void leave(bool clean) {
        if (!link_) return;
        NXLOG_I(kTag, "%s: %s at %.1f %.1f %.1f", a_.name.c_str(), clean ? "leaves (clean quit)" : "drops (no goodbye of the player)", pos_[0], pos_[1],
                pos_[2]);
        if (clean) link_->stop(proto::kByeClientQuit, "the bot left");
        else link_->stop(wl::kByeShutdown, "the bot dropped");
        link_.reset();
        conn_ = 0;
        joined_ = false;
    }

    void walking(bool on) {
        walk_ = on;
        NXLOG_I(kTag, "%s: %s", a_.name.c_str(), on ? "walks" : "stands still");
    }

    // The cell the bot stands in (x/z: position + 102400 over 100; y: position over 100).
    void own_cell(int* x, int* y, int* z) const {
        *x = static_cast<int>(std::floor((pos_[0] + 102400.f) / 100.f));
        *y = static_cast<int>(std::floor((pos_[1] + 0.2f) / 100.f));
        *z = static_cast<int>(std::floor((pos_[2] + 102400.f) / 100.f));
    }
    int member() const { return slot_; }
    // The first stack of the bag record (0: none).
    uint32_t first_item() const {
        for (const proto::BagSlot& s : bag_)
            if ((s.item & 0x1fff) && s.count) return s.item;
        return 0;
    }
    // The nearest ground item the server sent (net < 0) or that net slot: false when none is known.
    bool ground_item(int net, uint16_t* key, uint32_t* item) const {
        if (net < 0) {
            float best = 1e30f;
            for (const auto& [k, l] : items_) {
                const float dx = l.pos[0] - pos_[0], dy = l.pos[1] - pos_[1], dz = l.pos[2] - pos_[2], d = dx * dx + dy * dy + dz * dz;
                if (d < best) {
                    best = d;
                    net = k;
                }
            }
        }
        auto it = items_.find(static_cast<uint16_t>(net < 0 ? 0 : net));
        if (net < 0 || it == items_.end()) return false;
        *key = static_cast<uint16_t>(net);
        *item = it->second.item;
        return true;
    }
    const std::vector<proto::BagSlot>& bag() const { return bag_; }
    const View& view() const { return view_; }

    void send_intent(intents::Built b) {
        if (!link_ || !joined_) {
            NXLOG_W(kTag, "%s: %s not sent: not joined", a_.name.c_str(), b.what.c_str());
            return;
        }
        b.in.seq = ++intent_seq_;
        const std::vector<uint8_t> e = proto::encode(b.in);
        const bool ok = link_->send(conn_, wl::Channel::Reliable, proto::frame(proto::Kind::Intent, e.data(), e.size()));
        NXLOG_I(kTag, "%s: intent %u %s %s", a_.name.c_str(), b.in.seq, b.what.c_str(), ok ? "sent" : "COULD NOT be queued");
    }
    void choose(const std::vector<uint8_t>& picks) {
        picks_.insert(picks_.end(), picks.begin(), picks.end());
        NXLOG_I(kTag, "%s: %zu choice picks queued", a_.name.c_str(), picks_.size());
    }
    void answer_delay(double s) { answer_delay_ = s; }
    void answers(bool on) {
        answers_on_ = on;
        NXLOG_I(kTag, "%s: answers %s", a_.name.c_str(), on ? "on" : "off (the server's deadlines answer)");
    }

private:
    // P5a: a Present logged; a message or a choice list of its own talk answered after answer_delay_.
    void on_present(const proto::Present& p, double t) {
        if (p.type != proto::PresentType::Cue)
            NXLOG_I(kTag, "%s: present %s of talk %u (seq %u, lane %u, resident %u, causer %u)%s%s", a_.name.c_str(), proto::present_name(p.type),
                    p.talk, p.seq, p.lane, p.chara, p.causer, p.why.empty() ? "" : ": ", p.why.c_str());
        if (!answers_on_) return;
        proto::Answer a;
        a.talk = p.talk;
        a.seq = p.seq;
        if (p.type == proto::PresentType::Message) {
            a.type = proto::AnswerType::Advance;
        } else if (p.type == proto::PresentType::Choices) {
            a.type = proto::AnswerType::Choice;
            if (!picks_.empty()) {
                a.index = picks_.front();
                picks_.erase(picks_.begin());
            }
            if (a.index < p.choice_ids.size()) a.text_id = p.choice_ids[a.index];
            std::string ids;
            for (uint16_t id : p.choice_ids) ids += (ids.empty() ? "" : ", ") + std::to_string(id);
            NXLOG_I(kTag, "%s: choices %u: [%s]; picks %u", a_.name.c_str(), p.seq, ids.c_str(), a.index);
        } else return;
        for (const proto::TextPair& tp : p.texts)
            if (tp.raw != tp.expanded) NXLOG_I(kTag, "%s: text \"%s\" -> \"%s\"", a_.name.c_str(), tp.raw.c_str(), tp.expanded.c_str());
        due_.push_back({t + answer_delay_, a});
    }
    void send_answers(double t) {
        while (!due_.empty() && due_.front().first <= t && link_ && joined_) {
            const proto::Answer& a = due_.front().second;
            const std::vector<uint8_t> b = proto::encode(a);
            const bool ok = link_->send(conn_, wl::Channel::Reliable, proto::frame(proto::Kind::Answer, b.data(), b.size()));
            NXLOG_I(kTag, "%s: answer to talk %u seq %u: %s %u %s", a_.name.c_str(), a.talk, a.seq,
                    a.type == proto::AnswerType::Choice ? "pick" : "advance", a.index,
                    ok ? "sent" : "COULD NOT be queued");
            due_.erase(due_.begin());
        }
    }

public:
    void frame(double t) {
        if (!link_) return;
        for (const wl::Event& e : link_->poll()) {
            if (e.kind == wl::Event::Connected) {
                proto::Welcome w;
                std::string why;
                if (!proto::decode(e.data, &w, &why)) {
                    NXLOG_E(kTag, "%s: welcome does not parse: %s", a_.name.c_str(), why.c_str());
                    continue;
                }
                joined_ = true;
                slot_ = w.slot;
                NXLOG_I(kTag, "%s: joined session %08x as slot %u (%u/%u players) after %.2f s", a_.name.c_str(), w.session, w.slot, w.players,
                        w.max_players, t - join_s_);
            } else if (e.kind == wl::Event::Disconnected) {
                NXLOG_I(kTag, "%s: connection over: %s (code 0x%x %s): %s", a_.name.c_str(), wl::reason_name(e.reason), static_cast<unsigned>(e.code),
                        proto::code_name(e.code), e.text.c_str());
                ended_ = true;
            } else if (e.kind == wl::Event::Message) {
                on_message(e, t);
            }
        }
        if (ended_) {
            ended_ = false;
            link_.reset();
            joined_ = false;
            return;
        }
        send_answers(t);
        for (const proto::Travel& v : travel_.due(t)) send_travel(v);
        if (joined_ && have_place_ && !travel_.holding() && t - last_tx_ >= 1.0 / kHz) {
            last_tx_ = t;
            step(t);
            send(t);
        }
        if (t - log_s_ >= 5.0) {
            log_s_ = t;
            report(t);
        }
    }

private:
    void on_message(const wl::Event& e, double t) {
        const proto::KindInfo* k = nullptr;
        const uint8_t* body = nullptr;
        size_t n = 0;
        std::string why;
        if (!proto::parse(e.data, e.channel, &k, &body, &n, &why)) {
            NXLOG_W(kTag, "%s: message refused: %s", a_.name.c_str(), why.c_str());
            return;
        }
        ++rx_[k->name];
        rx_bytes_ += n;
        switch (k->kind) {
            case proto::Kind::Snapshot:
                NXLOG_I(kTag, "%s: snapshot of %zu bytes %.2f s after the join (thrown away)", a_.name.c_str(), n, t - join_s_);
                break;
            case proto::Kind::Place: {
                proto::Place p;
                if (!proto::decode(body, n, &p, &why)) break;
                place(p);
                break;
            }
            case proto::Kind::EntitySpawn: {
                proto::EntitySpawn s;
                if (!proto::decode(body, n, &s, &why)) break;
                if (s.kind == proto::EntityKind::Player)
                    NXLOG_I(kTag, "%s: player member %u spawned (server actor 0x%04x, look %zu bytes)%s", a_.name.c_str(), s.key, s.actor_id, s.look.size(),
                            s.key == slot_ ? " = this bot's own body" : "");
                proto::ItemLook l;
                if (s.kind == proto::EntityKind::Item && proto::decode_look(s.look, &l)) {
                    items_[s.key] = l;
                    if (t - join_s_ > 15.0 || items_.size() <= 3)
                        NXLOG_I(kTag, "%s: ground item %u: item 0x%x x%u at %.0f %.0f %.0f", a_.name.c_str(), s.key, l.item, l.count, l.pos[0], l.pos[1], l.pos[2]);
                }
                break;
            }
            case proto::Kind::EntityDespawn: {
                proto::EntityDespawn d;
                if (proto::decode(body, n, &d, &why) && d.kind == proto::EntityKind::Player) {
                    NXLOG_I(kTag, "%s: player member %u despawned", a_.name.c_str(), d.key);
                    others_.erase(d.key);
                }
                if (d.kind == proto::EntityKind::Item && items_.erase(d.key)) NXLOG_I(kTag, "%s: ground item %u gone", a_.name.c_str(), d.key);
                break;
            }
            case proto::Kind::CellDelta: {
                proto::CellDelta d;
                if (!proto::decode(body, n, &d, &why)) break;
                for (const proto::CellRow& r : d.rows) {
                    // the cell record (flags bit 0): +8 u16 block, +0xa u16 the anchored part
                    const unsigned blk = r.bytes.size() >= 0xc ? (r.bytes[8] | (r.bytes[9] << 8)) : 0;
                    const unsigned part = r.bytes.size() >= 0xc ? (r.bytes[0xa] | (r.bytes[0xb] << 8)) : 0;
                    NXLOG_I(kTag, "%s: cell (%d,%d,%d) is now block 0x%x, anchored part 0x%x (flags %u, %zu bytes)", a_.name.c_str(), r.x(), r.y(),
                            r.z(), blk & 0x7ff, part, r.flags, r.bytes.size());
                }
                break;
            }
            case proto::Kind::Present: {
                proto::Present p;
                if (proto::decode(body, n, &p, &why)) on_present(p, t);
                else NXLOG_W(kTag, "%s: present does not decode: %s", a_.name.c_str(), why.c_str());
                break;
            }
            case proto::Kind::Refusal: {
                proto::Refusal f;
                if (proto::decode(body, n, &f, &why))
                    NXLOG_I(kTag, "%s: the server refused intent %u (%s): %s", a_.name.c_str(), f.seq, proto::intent_name(f.type), f.why.c_str());
                break;
            }
            case proto::Kind::PlayerRecord: {
                proto::PlayerRecord r;
                if (!proto::decode(body, n, &r, &why)) break;
                bag_ = r.bag;
                int used = 0;
                std::string first;
                for (const proto::BagSlot& s : r.bag)
                    if ((s.item & 0x1fff) && s.count && ++used <= 6) {
                        char b[40];
                        std::snprintf(b, sizeof b, "%s0x%x x%u", first.empty() ? "" : ", ", s.item, s.count);
                        first += b;
                    }
                NXLOG_I(kTag, "%s: bag record: %d stacks, money %u (first: %s)", a_.name.c_str(), used, r.money, first.c_str());
                break;
            }
            case proto::Kind::FieldDelta: {
                proto::FieldDelta d;
                if (proto::decode(body, n, &d, &why)) view_.field_delta(d);
                break;
            }
            case proto::Kind::PlayerData: {
                proto::PlayerData p;
                if (proto::decode(body, n, &p, &why)) view_.player_data(p);
                break;
            }
            case proto::Kind::EntityState: {
                proto::EntityState s;
                if (!proto::decode(body, n, &s, &why)) break;
                if (s.part == 0) residents_.clear();
                for (const proto::EntityRow& r : s.rows) {
                    if (r.kind == proto::EntityKind::Player) others_[r.key] = {r.pos[0], r.pos[1], r.pos[2]};
                    if (r.kind == proto::EntityKind::Resident) residents_.push_back(r.key);
                }
                break;
            }
            case proto::Kind::Travel: {   // P7 (pkp_world_bot_travel.h)
                proto::Travel tr;
                if (!proto::decode(body, n, &tr, &why)) {
                    NXLOG_W(kTag, "%s: travel message does not decode: %s", a_.name.c_str(), why.c_str());
                    break;
                }
                bool began = false;
                for (const proto::Travel& o : travel_.on_message(tr, t, &began)) send_travel(o);
                if (began) {   // the old area: what was seen of it goes; the new area's Place restarts the walk
                    NXLOG_I(kTag, "%s: travel begins: %zu players, %zu ground items, %zu residents of the old area forgotten", a_.name.c_str(),
                            others_.size(), items_.size(), residents_.size());
                    others_.clear();
                    items_.clear();
                    residents_.clear();
                    have_place_ = false;
                }
                break;
            }
            case proto::Kind::Photo: {   // H19: island photo placements from the server (logged, not kept)
                proto::Photo ph;
                if (!proto::decode(body, n, &ph, &why)) {
                    NXLOG_W(kTag, "%s: photo message does not decode: %s", a_.name.c_str(), why.c_str());
                    break;
                }
                NXLOG_I(kTag, "%s: photo %s stage %u slot %u (%zu B, seq %u)", a_.name.c_str(), proto::photo_type_name(ph.type),
                        static_cast<unsigned>(ph.stage), static_cast<unsigned>(ph.subject_or_slot), ph.image.size(), ph.seq);
                break;
            }
            default: break;
        }
    }

    // The path continues from the record's place (a rejoin) or starts at --center.
    void place(const proto::Place& p) {
        float at[3] = {a_.center[0], a_.center[1], a_.center[2]};
        if (p.has) std::memcpy(at, p.pos, sizeof at);
        // the path's phase 0 is `at`: circle centre one radius to -x of it; line from it along +x
        origin_[0] = a_.path == "circle" ? at[0] - a_.radius : at[0];
        origin_[1] = at[1];
        origin_[2] = at[2];
        dist_ = 0;
        std::memcpy(pos_, at, sizeof pos_);
        have_place_ = true;
        placed_ = true;
        NXLOG_I(kTag, "%s: Place %s: starts at %.1f %.1f %.1f (%s path, radius %.0f, %.0f units/s)", a_.name.c_str(),
                p.has ? "from its record" : "none (first join)", at[0], at[1], at[2], a_.path.c_str(), a_.radius, a_.speed);
    }

    void step(double t) {
        const double dt = last_step_ > 0 ? std::min(t - last_step_, 0.2) : 0;
        last_step_ = t;
        if (!walk_) return;
        dist_ += static_cast<float>(a_.speed * dt);
        float nx, nz;
        if (a_.path == "circle") {
            const float ang = dist_ / a_.radius;
            nx = origin_[0] + a_.radius * std::cos(ang);
            nz = origin_[2] + a_.radius * std::sin(ang);
        } else {   // back and forth over 2 * radius
            const float span = 2 * a_.radius, d = std::fmod(dist_, 2 * span);
            nx = origin_[0] + (d < span ? d : 2 * span - d);
            nz = origin_[2];
        }
        const float dx = nx - pos_[0], dz = nz - pos_[2];
        if (dx * dx + dz * dz > 1e-4f) heading_ = std::atan2(dx, dz);   // the game's heading: 0 = +z, pi = -z (G0.6)
        pos_[0] = nx;
        pos_[2] = nz;
    }

    void send(double t) {
        proto::Position p;
        p.seq = ++seq_;
        std::memcpy(p.pos, pos_, sizeof p.pos);
        p.heading = heading_;
        p.flags = placed_ ? proto::kPosPlaced : 0;
        const std::vector<uint8_t> b = proto::encode(p);
        if (link_->send(conn_, wl::Channel::Unreliable, proto::frame(proto::Kind::Position, b.data(), b.size()))) ++tx_;
        if (p.seq == 1) NXLOG_I(kTag, "%s: first position %.1f %.1f %.1f, %.1f s after the join", a_.name.c_str(), pos_[0], pos_[1], pos_[2], t - join_s_);
    }

    void report(double t) {
        if (!link_) return;
        std::string kinds, others;
        for (const auto& [k, v] : rx_) kinds += std::string(kinds.empty() ? "" : ", ") + k + " " + std::to_string(v);
        char b[96];
        for (const auto& [k, p] : others_) {
            std::snprintf(b, sizeof b, "%s%u at %.0f %.0f %.0f", others.empty() ? "" : "; ", k, p[0], p[1], p[2]);
            others += b;
        }
        wl::Stats st;
        const bool have = link_->stats(conn_, &st);
        std::string res;
        for (size_t i = 0; i < residents_.size() && i < 12; ++i) res += (res.empty() ? "" : " ") + std::to_string(residents_[i]);
        NXLOG_I(kTag, "%s: slot %d, %s, at %.1f %.1f %.1f heading %.2f; %llu positions sent; in: %s (%llu bytes); players seen: %s; residents "
                      "streamed: %zu (%s); rtt %.1f ms, %.0f s in",
                a_.name.c_str(), joined_ ? slot_ : -1,
                joined_ ? (travel_.holding() ? "travelling" : have_place_ ? "walking its path" : "waiting for its place") : "joining", pos_[0],
                pos_[1], pos_[2], heading_, static_cast<unsigned long long>(tx_), kinds.c_str(), static_cast<unsigned long long>(rx_bytes_),
                others.empty() ? "none" : others.c_str(), residents_.size(), res.c_str(), have ? st.rtt_ms : -1.0, t - join_s_);
    }

    Args a_;
    View view_;                                   // the save bytes the field deltas brought (P6a, P6b)
    std::unique_ptr<wl::Endpoint> link_;
    wl::ConnId conn_ = 0;
    bool joined_ = false, placed_ = false, have_place_ = false, ended_ = false, walk_ = true;
    int slot_ = -1;
    unsigned joins_ = 0;
    uint32_t seq_ = 0;
    double join_s_ = 0, last_tx_ = 0, last_step_ = 0, log_s_ = 0;
    float origin_[3] = {}, pos_[3] = {}, heading_ = 0, dist_ = 0;
    uint64_t tx_ = 0, rx_bytes_ = 0;
    std::map<std::string, uint64_t> rx_;
    std::map<unsigned, std::array<float, 3>> others_;
    std::map<uint16_t, proto::ItemLook> items_;   // ground items the server sent (P4)
    std::vector<proto::BagSlot> bag_;             // this bot's bag record (P4)
    uint32_t intent_seq_ = 0;
    std::vector<uint8_t> picks_;                             // P5a: the next choice indexes
    std::vector<std::pair<double, proto::Answer>> due_;     // P5a: answers waiting for their time
    double answer_delay_ = 1.0;
    bool answers_on_ = true;
    Traveller travel_;                                       // P7
    std::vector<uint16_t> residents_;                        // the residents of the last entity state (the report's evidence)

    void send_travel(const proto::Travel& t) {
        if (!link_ || !joined_) {
            NXLOG_W(kTag, "%s: travel %s not sent: not joined", a_.name.c_str(), proto::travel_name(t.type));
            return;
        }
        const std::vector<uint8_t> e = proto::encode(t);
        const bool ok = link_->send(conn_, wl::Channel::Reliable, proto::frame(proto::Kind::Travel, e.data(), e.size()));
        NXLOG_I(kTag, "%s: travel %s for move %u (stage %u) %s", a_.name.c_str(), proto::travel_name(t.type), t.id, t.stage,
                ok ? "sent" : "COULD NOT be queued");
    }
};

// The commands file, followed like `tail -f`: each new full line is one command.
struct Commands {
    std::string path;
    std::streamoff at = 0;
    std::string partial;
    std::vector<std::string> take() {
        std::vector<std::string> out;
        if (path.empty()) return out;
        std::ifstream f(path, std::ios::binary);
        if (!f) return out;
        f.seekg(at);
        std::string chunk((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        at += static_cast<std::streamoff>(chunk.size());
        partial += chunk;
        size_t nl;
        while ((nl = partial.find('\n')) != std::string::npos) {
            std::string l = partial.substr(0, nl);
            partial.erase(0, nl + 1);
            while (!l.empty() && (l.back() == '\r' || l.back() == ' ')) l.pop_back();
            if (!l.empty()) out.push_back(l);
        }
        return out;
    }
};

// The intent commands (head of the file). False: not an intent command.
bool intent_command(Bot& bot, const std::string& line) {
    std::istringstream is(line);
    std::string verb;
    is >> verb;
    std::vector<std::string> w;
    for (std::string s; is >> s;) w.push_back(s);
    auto num = [](const std::string& s) { return std::strtoll(s.c_str(), nullptr, 0); };
    auto at = [&](size_t i) { return i < w.size() ? static_cast<int>(num(w[i])) : 0; };
    const int x = at(0), y = at(1), z = at(2);
    if (verb == "talk" && !w.empty()) {
        bot.send_intent(intents::talk(static_cast<uint16_t>(at(0))));
        return true;
    }
    if (verb == "choose") {
        std::vector<uint8_t> picks;
        for (size_t i = 0; i < w.size(); ++i) picks.push_back(static_cast<uint8_t>(at(i)));
        bot.choose(picks);
        return true;
    }
    if (verb == "answerdelay" && !w.empty()) {
        bot.answer_delay(std::strtod(w[0].c_str(), nullptr));
        return true;
    }
    if (verb == "answers" && !w.empty()) {
        bot.answers(w[0] != "off");
        return true;
    }
    // P6a: buy <entry> <count> [flag]; claim <id>; container <kind> <type> <id> <bag slot> <count>: that many of the bag slot's stack into
    // the container's first slot (a move into an empty container; the server checks the totals); peek <save root offset> <bytes>.
    if (verb == "buy" && !w.empty()) {
        bot.send_intent(intents::menu(proto::IntentType::Buy, {0, static_cast<uint32_t>(at(0)), static_cast<uint32_t>(w.size() > 1 ? at(1) : 1),
                                                                static_cast<uint32_t>(at(2))}));
        return true;
    }
    if (verb == "claim" && !w.empty()) {
        bot.send_intent(intents::menu(proto::IntentType::Claim, {static_cast<uint32_t>(at(0)), 0, 0, 0}));
        return true;
    }
    if (verb == "kit" && w.size() >= 3) {
        proto::BuildAction act = proto::BuildAction::Press;
        if (w.size() >= 4) {
            if (w[3] == "start") act = proto::BuildAction::Start;
            else if (w[3] == "recall") act = proto::BuildAction::Recall;
            else if (w[3] == "complete") act = proto::BuildAction::Complete;
        }
        bot.send_intent(intents::build_kit(x, y, z, act));
        return true;
    }
    if (verb == "container" && w.size() >= 5) {
        intents::Built b;
        std::string why;
        if (intents::container(bot.bag(), static_cast<uint32_t>(at(0)), static_cast<uint32_t>(at(1)), static_cast<uint32_t>(at(2)),
                               static_cast<size_t>(at(3)), static_cast<uint8_t>(at(4)), &b, &why))
            bot.send_intent(std::move(b));
        else NXLOG_W(kTag, "container move not sent: %s", why.c_str());
        return true;
    }
    if (verb == "peek" && w.size() >= 2) {
        bot.view().peek(static_cast<uint32_t>(num(w[0])), static_cast<size_t>(at(1)));
        return true;
    }
    return false;
}

}  // namespace

int main(int argc, char** argv) {
    Args a;
    for (int i = 1; i < argc; ++i) {
        const std::string k = argv[i];
        auto next = [&]() -> std::string { return i + 1 < argc ? argv[++i] : std::string(); };
        if (k == "--server") a.server = next();
        else if (k == "--relay") a.relay = next();
        else if (k == "--server-id") a.server_id = next();
        else if (k == "--name") a.name = next();
        else if (k == "--uuid") a.uuid = next();
        else if (k == "--look") a.look = next();
        else if (k == "--builds") a.builds = next();
        else if (k == "--runtime") a.runtime = next();
        else if (k == "--main") a.main = next();
        else if (k == "--sites") a.sites = next();
        else if (k == "--path") a.path = next();
        else if (k == "--radius") a.radius = std::strtof(next().c_str(), nullptr);
        else if (k == "--speed") a.speed = std::strtof(next().c_str(), nullptr);
        else if (k == "--cmds") a.cmds = next();
        else if (k == "--log") a.log = next();
        else if (k == "--no-join") a.join = false;
        else if (k == "--fuzz") a.fuzz = true;
        else if (k == "--center") {
            const std::string v = next();
            std::sscanf(v.c_str(), "%f,%f,%f", &a.center[0], &a.center[1], &a.center[2]);
        } else {
            std::fprintf(stderr, "unknown argument %s (see the head of pkp_world_bot.cpp)\n", k.c_str());
            return 2;
        }
    }
    nxrt::LogOptions lo;
    lo.path = a.log.c_str();
    lo.stderr_all = true;
    lo.keep_launches = 1;
    nxrt::log_init(lo);
    if (a.uuid.empty()) {   // the same name gives the same UUID, so a restarted bot is the same player
        char u[33];
        std::snprintf(u, sizeof u, "%016llx%016llx", static_cast<unsigned long long>(fnv("bot-a:" + a.name)),
                      static_cast<unsigned long long>(fnv("bot-b:" + a.name)));
        a.uuid = u;
    }
    if (a.look.empty()) a.look = kLooks[fnv(a.name) % (sizeof kLooks / sizeof kLooks[0])];
    if (!a.builds.empty()) {
        // the server writes its build line once its main is loaded: wait for it
        for (int i = 0; i < 600 && !read_builds(a.builds, &a); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(500));
        if (a.runtime.empty()) {
            NXLOG_E(kTag, "no build line in %s", a.builds.c_str());
            return 2;
        }
    }
    NXLOG_I(kTag, "%s: builds runtime %s, main %s, sites %s", a.name.c_str(), a.runtime.c_str(), a.main.c_str(), a.sites.c_str());
    Bot bot(a);
    if (a.join) bot.join();
    Commands cmds{a.cmds};
    bool fuzz_sent = false;
    double fuzz_at = 0;
    for (;;) {
        const double t = now_s();
        if (a.fuzz && !fuzz_sent && bot.joined() && bot.placed()) {
            bot.fuzz();
            fuzz_sent = true;
            fuzz_at = t;
        }
        if (a.fuzz && fuzz_sent && t - fuzz_at >= 5.0) {
            bot.leave(true);
            nxrt::log_shutdown();
            return 0;
        }
        for (const std::string& c : cmds.take()) {
            NXLOG_I(kTag, "%s: command '%s'", a.name.c_str(), c.c_str());
            if (c == "join") bot.join();
            else if (c == "fuzz") bot.fuzz();
            else if (c == "leave") bot.leave(true);
            else if (c == "drop") bot.leave(false);
            else if (c == "rejoin") {
                bot.leave(true);
                bot.join();
            } else if (c == "still") bot.walking(false);
            else if (c == "walk") bot.walking(true);
            else if (c.rfind("travel ", 0) == 0) bot.travel(static_cast<uint8_t>(std::strtoul(c.c_str() + 7, nullptr, 0)));
            else if (c == "dream leave") bot.dream_leave();
            else if (c.rfind("dream ", 0) == 0) {
                unsigned seed = 0, theme = 0, themed = 0;
                if (std::sscanf(c.c_str() + 6, "%i %u %u", &seed, &theme, &themed) >= 1)
                    bot.dream_enter(seed, static_cast<uint16_t>(theme), static_cast<uint8_t>(themed ? 1 : 0));
            }
            else if (c == "vote yes") bot.vote(proto::TravelVote::Yes);
            else if (c == "vote no") bot.vote(proto::TravelVote::No);
            else if (c == "vote none") bot.vote(proto::TravelVote::None);
            else if (intent_command(bot, c)) {
            } else if (c == "quit") {
                bot.leave(true);
                nxrt::log_shutdown();
                return 0;
            } else NXLOG_W(kTag, "%s: unknown command '%s'", a.name.c_str(), c.c_str());
        }
        bot.frame(t);
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
}
