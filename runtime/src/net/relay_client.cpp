// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
// The relay client of lobby.h (relay protocol v4, RELAY_PROTOCOL.md). Conn is one player's connection and link; it is shared by the RelayClient,
// its two threads and whoever holds link(), so the last owner may let go on any thread, the reader included.
// Locks: req_mu (one request at a time) > ev_mu (an event sink runs) ; mu (the state) is taken inside either and never held across a
// sink, a delivery or a blocking call; send_mu (the TCP writes) is taken with none of them but req_mu.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <map>
#include <mutex>
#include <optional>
#include <thread>
#include <utility>

#include "nxrt/log.h"

#include "lobby.h"
#include "relay_auth.h"
#include "relay_wire.h"
#include "tcp.h"
#include "udp.h"

namespace nxrt::vnet {
namespace {

using namespace wire;
using Clock = std::chrono::steady_clock;
using std::chrono::milliseconds;

constexpr int kSendTimeoutMs = 5000, kSilentPings = 3;              // no frame for this many pings: the relay is gone
constexpr auto kRedialAfter = milliseconds(3000);                   // after a failed connect; the game scans every second or so
constexpr int kUdpRecvMs = 100;                                     // also how fast the probes go out and the thread sees a stop
constexpr auto kProbeFast = milliseconds(100), kProbeSlow = milliseconds(5000), kProbeFastFor = milliseconds(3000);
constexpr auto kUdpLost = milliseconds(15000);

struct Request {
    uint8_t answer = 0;   // the frame type that ends it; 0: none waits
    int result = kLobbyTimeout;
    bool done = false;
    Joined joined;
    std::vector<Room> rooms;
    uint8_t other_build = 0, other_mods = 0;
};

class Conn final : public Link, public std::enable_shared_from_this<Conn> {
public:
    explicit Conn(const RelayOptions& o)
        : opt_(o), has_code_(o.room_key != Key16{}), keys_(has_code_ ? auth::room_keys(o.room_key) : auth::RoomKeys{}) {}

    int connect() {
        std::lock_guard<std::mutex> rq(req_mu_);
        return connect_locked();
    }

    void close() {   // no thread is waited for: each holds this object and ends on its own
        std::lock_guard<std::mutex> lk(mu_);
        drop_locked();
        cv_.notify_all();
    }

    bool connected() const {
        std::lock_guard<std::mutex> lk(mu_);
        return line_ && line_->up;
    }

    int scan(uint64_t lcid, uint16_t scene, std::vector<Room>* out) {
        const GameId game = game_id();
        Out o(kScan);
        o.u64(lcid).u16(scene);
        write_game(o, game);
        Request r;
        if (const int e = request(o.finish(), kRoomList, false, &r)) return e;
        std::erase_if(r.rooms, [&](const Room& x) { return x.game != game; });
        note_others(r.other_build, r.other_mods);
        *out = std::move(r.rooms);
        return kLobbyOk;
    }

    int create(const RoomConfig& c, Joined* out) {
        Out o(kCreate);
        o.u64(c.local_comm_id).u16(c.scene_id).u16(static_cast<uint16_t>(c.comm_version)).u8(c.node_count_max).u8(c.security_mode);
        o.raw(c.pass_hash.data(), 16);
        write_game(o, game_id());
        o.raw(keys_.join_key.data(), 16).str(opt_.nickname, kMaxNick).blob(c.adv);
        return enter(o.finish(), out);
    }

    int join(uint32_t room, int16_t ver, const Key16& pass, Joined* out) {
        if (const int e = connect()) return e;
        Key16 proof{};
        if (has_code_) {
            std::lock_guard<std::mutex> lk(mu_);
            if (!line_) return kLobbyNoServer;
            proof = auth::join_proof(keys_.join_key, line_->challenge, line_->client, room);
        }
        Out o(kJoin);
        o.u32(room).u16(static_cast<uint16_t>(ver)).raw(pass.data(), 16);
        write_game(o, game_id());
        o.raw(proof.data(), 16).str(opt_.nickname, kMaxNick);
        return enter(o.finish(), out);
    }

    void leave() {
        std::lock_guard<std::mutex> rq(req_mu_);
        std::shared_ptr<Line> l;
        {
            std::lock_guard<std::mutex> lk(mu_);
            if (!me_) return;
            leave_locked();
            l = line_;
        }
        send_frame(l, Out(kLeave).finish());
    }

    int in_room_frame(std::vector<uint8_t> f) {   // ADVERTISE, REJECT: no answer of their own
        std::shared_ptr<Line> l;
        {
            std::lock_guard<std::mutex> lk(mu_);
            if (!me_) return kLobbyState;
            if (me_->node_id != 0) return kLobbyNotHost;
            l = line_;
        }
        return send_frame(l, f) ? kLobbyOk : kLobbyNoServer;
    }

    Room room() const {
        std::lock_guard<std::mutex> lk(mu_);
        return room_;
    }
    bool in_room() const {
        std::lock_guard<std::mutex> lk(mu_);
        return me_.has_value();
    }
    void set_events(LobbyEvents ev) {
        std::lock_guard<std::mutex> lk(ev_mu_);
        ev_ = std::move(ev);
    }
    bool udp_active() const {
        std::lock_guard<std::mutex> lk(mu_);
        return udp_on_;
    }
    std::string server_version() const {
        std::lock_guard<std::mutex> lk(mu_);
        return server_version_;
    }

    // Link
    uint32_t local_ip() const override {
        std::lock_guard<std::mutex> lk(mu_);
        return me_ ? me_->vip : 0;
    }
    bool send(const Datagram& d) override {
        if (d.data.size() > kMaxDatagram) return false;
        auth::Route r{0, d.src_port, d.dst_ip, d.dst_port};
        std::optional<auth::Tagger> tagger;
        std::shared_ptr<Line> l;
        uint64_t token = 0, counter = 0;
        {
            std::lock_guard<std::mutex> lk(mu_);
            if (!me_ || !line_) return false;
            r.src_ip = me_->vip;
            l = line_;
            if (udp_on_) token = token_;
            if (tagger_) {
                if (++sent_ == 0) return false;   // 2^32 datagrams in one seat: the counters may not repeat
                tagger = tagger_;
                counter = (uint64_t{seat_} << 32) | sent_;
            }
        }
        const size_t len = d.data.size() + (tagger ? kTrailer : 0);
        auto put = [&](std::vector<uint8_t>& b) {
            put_le(b, r.src_port, 2);
            put_le(b, r.dst_ip, 4);
            put_le(b, r.dst_port, 2);
        };
        auto put_data = [&](std::vector<uint8_t>& b) {
            b.insert(b.end(), d.data.begin(), d.data.end());
            if (!tagger) return;
            const Key16 t = tagger->tag(counter, r, d.data);
            put_le(b, counter, 8);
            b.insert(b.end(), t.begin(), t.end());
        };
        if (token && kUDataHdr + len <= kUMaxPacket) {
            std::vector<uint8_t> b;
            b.reserve(kUDataHdr + len);
            b.push_back(kUData);
            put_le(b, token, 8);
            put(b);
            put_data(b);
            std::lock_guard<std::mutex> lk(mu_);
            if (udp_on_) udp::send(udp_, b.data(), b.size());   // what UDP does not take is lost, as on the air
            return true;
        }
        Out o(kDatagram);
        o.b.reserve(4 + 1 + 10 + len);
        put(o.b);
        o.u16(static_cast<uint16_t>(len));
        put_data(o.b);
        return send_frame(l, o.finish());
    }

private:
    // One TCP connection. The reader closes the socket; everyone else only shuts it down.
    struct Line {
        tcp::Handle h = tcp::kBad;
        bool up = false;               // WELCOME came (mu_)
        bool closed = false;           // the socket is gone (send_mu)
        std::mutex send_mu;
        uint32_t client = 0;           // WELCOME (mu_)
        Key16 challenge{};
        std::atomic<Clock::rep> heard{Clock::now().time_since_epoch().count()};   // the last frame from the relay
    };

    GameId game_id() const { return opt_.game ? opt_.game() : GameId{}; }

    static bool send_frame(const std::shared_ptr<Line>& l, const std::vector<uint8_t>& f) {
        if (!l) return false;
        std::lock_guard<std::mutex> lk(l->send_mu);
        return !l->closed && tcp::send_all(l->h, f.data(), f.size());
    }
    static void shut(const std::shared_ptr<Line>& l) {
        std::lock_guard<std::mutex> lk(l->send_mu);
        if (!l->closed) tcp::shutdown(l->h);
    }

    // ---- the state (caller holds mu_) ----------------------------------------------------------------------------------------------------
    void udp_stop_locked() {
        token_ = 0;
        udp_on_ = false;
        if (udp_ != udp::kBad && !udp_reading_) udp::close(std::exchange(udp_, udp::kBad));   // else the keeper closes it
    }
    void leave_locked() {
        me_.reset();
        room_ = {};
        tagger_.reset();
        seen_.clear();
        udp_stop_locked();
    }
    void drop_locked() {   // gives the connection up; its reader notices and ends
        leave_locked();
        if (const auto l = std::exchange(line_, nullptr)) shut(l);
    }

    // ---- requests (caller holds req_mu_) ---------------------------------------------------------------------------------------------------
    int connect_locked() {
        {
            std::lock_guard<std::mutex> lk(mu_);
            if (line_ && line_->up) return kLobbyOk;
            if (last_fail_ && Clock::now() - failed_at_ < kRedialAfter) return last_fail_;
        }
        const int e = dial();
        std::lock_guard<std::mutex> lk(mu_);
        last_fail_ = e;
        failed_at_ = Clock::now();
        if (e) drop_locked();
        return e;
    }

    int dial() {
        std::string why;
        const tcp::Handle h = tcp::dial(opt_.host, opt_.port, opt_.timeout_ms, kSendTimeoutMs, &why);
        if (h == tcp::kBad) {
            note_connect(why);
            return kLobbyNoServer;
        }
        auto l = std::make_shared<Line>();
        l->h = h;
        Request r;
        {
            std::lock_guard<std::mutex> lk(mu_);
            line_ = l;
            r.answer = kWelcome;
            pending_ = &r;
        }
        std::thread([self = shared_from_this(), l] { self->read_loop(l); }).detach();
        std::thread([self = shared_from_this(), l] { self->keep_loop(l); }).detach();
        Out o(kHello);
        // the version byte and a zero: relays before v4 read them as their 16-bit version and answer "older than the game"
        o.u8(kRelayProto).u8(0).str(opt_.build_stamp.empty() ? build_stamp() : opt_.build_stamp).str(opt_.password).raw(keys_.room_id.data(), 16);
        send_frame(l, o.finish());
        const int e = await(r);
        note_connect(e ? lobby_err_str(e) : "");
        return e;
    }

    int await(Request& r) {
        std::unique_lock<std::mutex> lk(mu_);
        cv_.wait_for(lk, milliseconds(opt_.timeout_ms), [&] { return r.done; });
        pending_ = nullptr;
        return r.done ? r.result : kLobbyTimeout;
    }

    // `entering`: CREATE or JOIN, only from outside a room.
    int request(const std::vector<uint8_t>& f, uint8_t answer, bool entering, Request* r) {
        std::lock_guard<std::mutex> rq(req_mu_);
        if (const int e = connect_locked()) return e;
        std::shared_ptr<Line> l;
        {
            std::lock_guard<std::mutex> lk(mu_);
            if (entering && me_) return kLobbyState;
            if (!line_) return kLobbyNoServer;
            l = line_;
            r->answer = answer;
            pending_ = r;
        }
        if (!send_frame(l, f)) shut(l);   // the reader ends and answers the request
        const int e = await(*r);
        if (e == kLobbyTimeout) {   // its answer may still come (a room this lobby does not know it is in): start over
            std::lock_guard<std::mutex> lk(mu_);
            drop_locked();
        }
        return e;
    }
    int enter(const std::vector<uint8_t>& f, Joined* out) {
        Request r;
        const int e = request(f, kJoined, true, &r);
        if (!e) *out = r.joined;
        return e;
    }

    // ---- log lines, each once per change ------------------------------------------------------------------------------------------------
    void note_connect(const std::string& why) {
        const std::string now = why.empty() ? "ok" : why;
        if (std::exchange(connect_note_, now) == now) return;
        if (why.empty()) NXLOG_I("net", "ldn: relay %s:%u connected", opt_.host.c_str(), opt_.port);
        else NXLOG_W("net", "ldn: relay %s:%u: %s", opt_.host.c_str(), opt_.port, why.c_str());
    }
    void note_others(uint8_t build, uint8_t mods) {
        std::lock_guard<std::mutex> lk(mu_);
        if (std::exchange(others_, {build, mods}) == std::pair{build, mods} || (!build && !mods)) return;
        NXLOG_I("net", "ldn: relay %s:%u: not listed: %u room(s) of another game version, %u with other gameplay mods", opt_.host.c_str(),
                opt_.port, build, mods);
    }

    // ---- the reader thread -----------------------------------------------------------------------------------------------------------------
    void read_loop(const std::shared_ptr<Line>& l) {
        log_set_thread_name("relay-read");
        std::vector<uint8_t> f;
        for (;;) {
            uint8_t head[4];
            if (!tcp::recv_all(l->h, head, sizeof head)) break;
            const uint32_t n = static_cast<uint32_t>(get_le(head, 4));
            if (n == 0 || n > kMaxFrame) break;
            f.resize(n);
            if (!tcp::recv_all(l->h, f.data(), n)) break;
            l->heard = Clock::now().time_since_epoch().count();
            if (!frame(l, f[0], In(f.data() + 1, n - 1))) {
                NXLOG_W("net", "ldn: relay: a malformed message of type 0x%02x: disconnecting", f[0]);
                break;
            }
        }
        {
            std::lock_guard<std::mutex> lk(l->send_mu);
            l->closed = true;
            tcp::close(l->h);
        }
        bool was_in = false;
        {
            std::lock_guard<std::mutex> lk(mu_);
            if (line_ != l) return;   // given up by close() or a timeout, which said so themselves
            was_in = me_.has_value();
            leave_locked();
            line_.reset();
            finish_locked(kLobbyNoServer);
            cv_.notify_all();
        }
        if (was_in) fire_left(LeftReason::ConnectionLost);
    }

    void finish_locked(int result) {
        if (!pending_ || pending_->done) return;
        pending_->result = result;
        pending_->done = true;
        cv_.notify_all();
    }
    Request* waiting_locked(uint8_t type) { return pending_ && !pending_->done && pending_->answer == type ? pending_ : nullptr; }

    void fire_left(LeftReason why) {
        std::lock_guard<std::mutex> lk(ev_mu_);
        if (ev_.left) ev_.left(why);
    }

    // False: malformed. A frame of an unknown type is one a later relay may send: skipped.
    bool frame(const std::shared_ptr<Line>& l, uint8_t type, In in) {
        switch (type) {
            case kWelcome: {
                const uint32_t client = in.u32();
                const Key16 challenge = in.b16();
                std::string version = in.str();
                if (!in.done()) return false;
                std::lock_guard<std::mutex> lk(mu_);
                if (line_ != l) return true;
                l->client = client;
                l->challenge = challenge;
                l->up = true;
                server_version_ = std::move(version);
                if (waiting_locked(kWelcome)) finish_locked(kLobbyOk);
                return true;
            }
            case kError: {
                const uint16_t code = in.u16();
                const std::string msg = in.str();
                if (!in.done() || code == 0) return false;
                NXLOG_I("net", "ldn: relay: %s (error %u)", msg.c_str(), code);
                std::lock_guard<std::mutex> lk(mu_);
                finish_locked(code);
                return true;
            }
            case kRoomList: return room_list(in);
            case kJoined: {
                Joined j;
                j.room_id = in.u32();
                j.vip = in.u32();
                j.node_id = in.u8();
                const uint32_t seat = in.u32();
                const Key16 salt = in.b16();
                if (!in.done() || j.room_id == 0 || j.node_id >= kMaxNodes) return false;
                std::lock_guard<std::mutex> lk(mu_);
                Request* r = line_ == l ? waiting_locked(kJoined) : nullptr;
                if (!r) return true;
                me_ = j;
                room_ = {};
                room_.room_id = j.room_id;
                seat_ = seat;
                sent_ = 0;
                seen_.clear();
                tagger_.reset();
                // no salt: an open room, which a visitor with a code may be in; a host with a code knows its room has it whatever the relay says
                if (has_code_ && (salt != Key16{} || j.node_id == 0)) tagger_.emplace(keys_, salt);
                r->joined = j;
                finish_locked(kLobbyOk);
                return true;
            }
            case kRoomState: return room_state(in);
            case kSDatagram: {
                auth::Route r;
                r.src_ip = in.u32();
                r.src_port = in.u16();
                r.dst_ip = in.u32();
                r.dst_port = in.u16();
                const size_t n = in.u16();
                if (!in.need(n) || in.o + n != in.n) return false;
                inbound(r, in.p + in.o, n);
                return true;
            }
            case kLeft: {
                const uint16_t why = in.u16();
                if (!in.done()) return false;
                if (why == static_cast<uint16_t>(LeftReason::YouLeft)) return true;   // leave() has done it all
                {
                    std::lock_guard<std::mutex> lk(mu_);
                    if (!me_) return true;
                    leave_locked();
                }
                fire_left(static_cast<LeftReason>(why));
                return true;
            }
            case kUdpOffer: {
                const uint64_t token = in.u64();
                const uint16_t port = in.u16();
                if (!in.done()) return false;
                if (opt_.udp && token && port) udp_start(l, token, opt_.udp_test_port ? opt_.udp_test_port : port);
                return true;
            }
            case kPong:
            default: return true;
        }
    }

    bool room_list(In& in) {
        const uint8_t more = in.u8(), count = in.u8(), other_build = in.u8(), other_mods = in.u8();
        std::vector<Room> rooms;
        for (uint8_t i = 0; i < count && in.ok; ++i) rooms.push_back(read_room(in));
        if (!in.done()) return false;
        std::lock_guard<std::mutex> lk(mu_);
        Request* r = waiting_locked(kRoomList);
        if (!r) return true;
        if (r->rooms.size() + rooms.size() > kMaxListed) return false;
        std::move(rooms.begin(), rooms.end(), std::back_inserter(r->rooms));
        r->other_build = other_build;
        r->other_mods = other_mods;
        if (!more) finish_locked(kLobbyOk);
        return true;
    }

    bool room_state(In& in) {
        Room r = read_room(in);
        if (!in.done()) return false;
        {
            std::lock_guard<std::mutex> lk(mu_);
            if (!me_ || r.room_id != me_->room_id) return true;   // of the room this lobby just left
            room_ = r;
        }
        std::lock_guard<std::mutex> lk(ev_mu_);
        if (ev_.room_state) ev_.room_state(r);
        return true;
    }

    // ---- datagrams (the reader thread and the keeper) --------------------------------------------------------------------------------------
    void inbound(const auth::Route& r, const uint8_t* p, size_t n) {
        std::optional<auth::Tagger> tagger;
        {
            std::lock_guard<std::mutex> lk(mu_);
            if (!me_ || r.src_ip == me_->vip || !same_subnet(r.src_ip, me_->vip)) return;
            if (r.dst_ip != me_->vip && !(is_subnet_broadcast(r.dst_ip) && same_subnet(r.dst_ip, me_->vip))) return;
            tagger = tagger_;
        }
        if (tagger) {
            if (n < kTrailer) return refused("no tag");
            n -= kTrailer;
            const uint64_t counter = get_le(p + n, 8);
            Key16 tag;
            std::memcpy(tag.data(), p + n + 8, tag.size());
            if (!auth::equal(tag, tagger->tag(counter, r, {p, n}))) return refused("a wrong tag");
            std::lock_guard<std::mutex> lk(mu_);
            if (!me_) return;
            if (!seen_[r.src_ip].accept(counter)) return refused("received before");
        }
        if (n > kMaxDatagram) return;
        deliver({r.src_ip, r.src_port, r.dst_ip, r.dst_port, std::vector<uint8_t>(p, p + n)});
    }
    void refused(const char* why) {   // the 1st, 2nd, 4th, 8th ... so a flood stays readable
        const uint64_t n = ++refused_;
        if ((n & (n - 1)) == 0) NXLOG_W("net", "ldn: relay: a game datagram was dropped: %s (%llu so far)", why, static_cast<unsigned long long>(n));
    }

    // ---- the keeper thread: pings, and the UDP path ----------------------------------------------------------------------------------------
    void udp_start(const std::shared_ptr<Line>& l, uint64_t token, uint16_t port) {
        std::string why;
        const udp::Handle u = udp::open(tcp::peer_ip(l->h), port, kUdpRecvMs, &why);
        if (u == udp::kBad) {
            NXLOG_W("net", "ldn: relay UDP path: %s: datagrams stay on TCP", why.c_str());
            return;
        }
        std::lock_guard<std::mutex> lk(mu_);
        if (!me_ || line_ != l || udp_ != udp::kBad) {   // left again, or the keeper still reads the last room's socket: TCP carries this one
            udp::close(u);
            return;
        }
        udp_ = u;
        token_ = token;
        udp_since_ = udp_heard_ = Clock::now();
        udp_probe_ = {};
        cv_.notify_all();
    }

    void keep_loop(const std::shared_ptr<Line>& l) {
        log_set_thread_name("relay-keep");
        const auto ping = milliseconds(opt_.ping_ms);
        auto next = Clock::now() + ping;
        uint32_t nonce = 0;
        std::vector<uint8_t> buf(kUMaxPacket);
        std::unique_lock<std::mutex> lk(mu_);
        while (line_ == l) {
            const auto now = Clock::now();
            if (now >= next) {
                next = now + ping;
                const Clock::time_point heard{Clock::duration(l->heard.load())};
                lk.unlock();
                if (now - heard > kSilentPings * ping) {
                    NXLOG_W("net", "ldn: relay %s:%u does not answer any more", opt_.host.c_str(), opt_.port);
                    shut(l);   // the reader ends and reports it
                    return;
                }
                send_frame(l, Out(kPing).u32(++nonce).finish());
                lk.lock();
                continue;
            }
            if (udp_ == udp::kBad) {
                cv_.wait_until(lk, next);
                continue;
            }
            udp_turn(l, lk, buf);
        }
        udp_stop_locked();
    }

    // One turn of the UDP path: a probe when one is due, the 15 s rule, then up to kUdpRecvMs for a packet. Called and returns with lk held.
    void udp_turn(const std::shared_ptr<Line>& l, std::unique_lock<std::mutex>& lk, std::vector<uint8_t>& buf) {
        const auto now = Clock::now();
        const uint64_t token = token_;
        if (now - udp_probe_ >= (!udp_on_ && now - udp_since_ < kProbeFastFor ? kProbeFast : kProbeSlow)) {
            udp_probe_ = now;
            std::vector<uint8_t> b{kUHello};
            put_le(b, token, 8);
            udp::send(udp_, b.data(), b.size());
        }
        const bool lost = udp_on_ && now - udp_heard_ >= kUdpLost;
        if (lost) {
            udp_on_ = false;
            udp_since_ = now;
        }
        const udp::Handle u = udp_;
        udp_reading_ = true;
        lk.unlock();
        if (lost) udp_mode(l, false);
        const int n = udp::recv(u, buf.data(), buf.size());
        if (n > 0 && static_cast<size_t>(n) <= buf.size()) udp_packet(l, token, buf.data(), static_cast<size_t>(n));
        else if (n < 0) std::this_thread::sleep_for(milliseconds(kUdpRecvMs));   // a failed socket: the probes go on, without spinning
        lk.lock();
        udp_reading_ = false;
        if (token_ != token) udp::close(std::exchange(udp_, udp::kBad));   // the room was left meanwhile
    }

    void udp_packet(const std::shared_ptr<Line>& l, uint64_t token, const uint8_t* p, size_t n) {
        if (n < kUHdr || get_le(p + 1, 8) != token) return;
        if (p[0] == kUAck && n == kUHdr) {
            bool up;
            {
                std::lock_guard<std::mutex> lk(mu_);
                if (token_ != token) return;
                udp_heard_ = Clock::now();
                up = !std::exchange(udp_on_, true);
            }
            if (up) udp_mode(l, true);
        } else if (p[0] == kUSData && n >= kUSDataHdr) {
            const auth::Route r{static_cast<uint32_t>(get_le(p + 9, 4)), static_cast<uint16_t>(get_le(p + 13, 2)),
                                static_cast<uint32_t>(get_le(p + 15, 4)), static_cast<uint16_t>(get_le(p + 19, 2))};
            inbound(r, p + kUSDataHdr, n - kUSDataHdr);
        }
    }
    void udp_mode(const std::shared_ptr<Line>& l, bool on) {
        NXLOG_I("net", "ldn: relay UDP path %s", on ? "up" : "lost: datagrams go over TCP");
        send_frame(l, Out(kUdpMode).u8(on).finish());
    }

    const RelayOptions opt_;
    const bool has_code_;
    const auth::RoomKeys keys_;

    std::mutex req_mu_;
    std::string connect_note_;       // req_mu_: the last connect line logged

    std::mutex ev_mu_;
    LobbyEvents ev_;

    std::atomic<uint64_t> refused_{0};

    mutable std::mutex mu_;          // everything below
    std::condition_variable cv_;     // a request is answered, a UDP path starts, the connection is given up
    std::shared_ptr<Line> line_;
    int last_fail_ = kLobbyOk;
    Clock::time_point failed_at_{};
    std::string server_version_;
    std::pair<uint8_t, uint8_t> others_{};
    Request* pending_ = nullptr;
    std::optional<Joined> me_;       // in a room
    Room room_;
    std::optional<auth::Tagger> tagger_;   // the room has a code
    uint32_t seat_ = 0, sent_ = 0;
    std::map<uint32_t, auth::ReplayWindow> seen_;   // by the sender's address
    udp::Handle udp_ = udp::kBad;
    bool udp_reading_ = false;       // the keeper waits on udp_ without mu_
    uint64_t token_ = 0;             // 0: no UDP path
    bool udp_on_ = false;
    Clock::time_point udp_since_{}, udp_heard_{}, udp_probe_{};
};

class RelayClient final : public Lobby {
public:
    explicit RelayClient(const RelayOptions& o) : c_(std::make_shared<Conn>(o)) {}
    ~RelayClient() override { c_->close(); }
    int connect() override { return c_->connect(); }
    bool connected() const override { return c_->connected(); }
    int scan(uint64_t lcid, uint16_t scene, std::vector<Room>* out) override { return c_->scan(lcid, scene, out); }
    int create(const RoomConfig& cfg, Joined* out) override { return c_->create(cfg, out); }
    int join(uint32_t room, int16_t ver, const Key16& pass, Joined* out) override { return c_->join(room, ver, pass, out); }
    void leave() override { c_->leave(); }
    int set_advertise(const std::vector<uint8_t>& adv) override { return c_->in_room_frame(Out(kAdvertise).blob(adv).finish()); }
    int reject(uint32_t vip) override { return c_->in_room_frame(Out(kReject).u32(vip).finish()); }
    Room room() const override { return c_->room(); }
    bool in_room() const override { return c_->in_room(); }
    std::shared_ptr<Link> link() override { return c_; }
    void set_events(LobbyEvents ev) override { c_->set_events(std::move(ev)); }
    bool udp_active() const override { return c_->udp_active(); }
    std::string server_version() const override { return c_->server_version(); }

private:
    std::shared_ptr<Conn> c_;
};

}  // namespace

std::shared_ptr<Lobby> make_relay_client(const RelayOptions& opt) { return std::make_shared<RelayClient>(opt); }

bool parse_server(const std::string& s, std::string* host, uint16_t* port) {
    const size_t a = s.find_first_not_of(" \t"), b = s.find_last_not_of(" \t");
    if (a == std::string::npos) return false;
    const std::string t = s.substr(a, b - a + 1);
    const size_t colon = t.find(':');
    uint32_t p = kRelayDefaultPort;
    if (colon != std::string::npos) {
        const std::string digits = t.substr(colon + 1);
        if (digits.empty() || digits.size() > 5 || digits.find_first_not_of("0123456789") != std::string::npos) return false;
        p = static_cast<uint32_t>(std::stoul(digits));
    }
    if (colon == 0 || p == 0 || p > 0xFFFF) return false;
    *host = t.substr(0, colon);
    *port = static_cast<uint16_t>(p);
    return true;
}

const char* build_stamp() {
#ifdef NXRT_BUILD_STAMP
    return NXRT_BUILD_STAMP;
#else
    return "nxrt";
#endif
}

const char* lobby_err_str(int e) {
    switch (e) {
        case kLobbyOk: return "ok";
        case kLobbyBadProto: return "update needed: the relay and this game speak different Link Play versions";
        case kLobbyBuild: return "the room runs another game version";
        case kLobbyPassword: return "wrong password";
        case kLobbyRoomFull: return "no room left";
        case kLobbyNoRoom: return "the room does not exist any more";
        case kLobbyVersion: return "the room runs another communication version";
        case kLobbyNotHost: return "only the host can do that";
        case kLobbyRejected: return "the host turned this player away";
        case kLobbyRate: return "too many requests";
        case kLobbyBadFrame: return "the relay did not understand a message";
        case kLobbyRoomCode: return "wrong room code";
        case kLobbyMods: return "the room has other gameplay mods";
        case kLobbyTimeout: return "no answer in time";
        case kLobbyNoServer: return "no connection to the relay";
        case kLobbyState: return "not possible in this state";
        default: return "unknown error";
    }
}

}  // namespace nxrt::vnet
