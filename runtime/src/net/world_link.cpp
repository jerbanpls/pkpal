// SPDX-License-Identifier: GPL-3.0-or-later
// nxrt/world_link.h: the endpoint (server or client), its pump thread and the handshake. One lock guards every peer and the event queue;
// the pump holds it while it handles a batch of datagrams and the timers, the API takes it briefly. Socket sends are non-blocking.
#include "nxrt/world_link.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <deque>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <thread>
#include <utility>

#include "nxrt/entropy.h"
#include "nxrt/log.h"
#include "world_link_conn.h"
#include "world_link_socket.h"
#include "world_link_wire.h"

namespace nxrt::world_link {

const char* reason_name(Reason r) {
    switch (r) {
        case Reason::Closed: return "closed";
        case Reason::PeerClosed: return "peer closed";
        case Reason::Refused: return "refused";
        case Reason::NoAnswer: return "no answer";
        case Reason::TimedOut: return "timed out";
        case Reason::Stalled: return "stalled";
        case Reason::Protocol: return "protocol error";
        case Reason::Overflow: return "queue overflow";
    }
    return "?";
}

namespace wire {
const char* kind_name(uint8_t k) {
    switch (k) {
        case kConnect: return "CONNECT";
        case kAccept: return "ACCEPT";
        case kRefuse: return "REFUSE";
        case kBye: return "BYE";
        case kData: return "DATA";
        case kAck: return "ACK";
        case kUnrel: return "UNREL";
        case kPing: return "PING";
        case kPong: return "PONG";
        default: return "?";
    }
}
}  // namespace wire

namespace {

constexpr int kPumpWaitMs = 2;            // the longest a queued send waits for the pump
constexpr int64_t kConnectEveryUs = 250000;
constexpr int64_t kRelayRegisterEveryUs = 5000000;   // T1 2.2: keep NAT mapping and relay registration alive every 5 s
constexpr int64_t kGoneUs = 10000000;     // a finished connection's goodbye is repeated to its late packets this long
constexpr int64_t kAnswerEveryUs = 250000;   // at most one repeated goodbye / refusal per finished connection per this
constexpr int64_t kLogEveryUs = 1000000;
constexpr size_t kBatch = 512;            // datagrams read per pump pass before the timers run

int64_t now_us() {
    return std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

using Key = std::pair<Addr, uint64_t>;

// A count of something dropped, logged at most once a second with the count since the last line.
struct Limited {
    uint64_t count = 0, logged = 0;
    int64_t last_us = 0;
    std::string last_what;
};

class EndpointImpl final : public Endpoint {
public:
    EndpointImpl(bool server, const Options& opt) : server_(server), opt_(opt) {}
    ~EndpointImpl() override { stop(kByeShutdown, "shutting down"); }

    bool start_server(std::string* err) {
        if (!opt_.relay_address.empty()) {
            if (opt_.relay_id.empty() || opt_.relay_id.size() > 32) {
                *err = "relay_id must be 1..32 characters when relay_address is set";
                return false;
            }
            if (!resolve(opt_.relay_address, opt_.relay_port, &relay_addr_, err)) return false;
            entropy::fill(relay_secret_, sizeof relay_secret_);
            use_relay_ = true;
        }
        if (!sock_.open(opt_.port, err)) return false;
        NXLOG_I(opt_.log_tag, "listening on UDP port %u (max %zu connections, timeout %d ms, keepalive %d ms, send budget %llu B/s per "
                "connection, receive limit %u packets/s per connection)", static_cast<unsigned>(sock_.port()), opt_.max_conns,
                opt_.timeout_ms, opt_.keepalive_ms, static_cast<unsigned long long>(opt_.send_bytes_per_s), opt_.recv_packets_per_s);
        if (use_relay_) {
            send_relay_register(now_us());
            NXLOG_I(opt_.log_tag, "relay: registering server id '%s' with %s every 5 s", opt_.relay_id.c_str(), relay_addr_.str().c_str());
        }
        th_ = std::thread([this] { run(); });
        return true;
    }

    bool start_client(const std::string& address, std::vector<uint8_t> hello, std::string* err) {
        if (hello.size() > kMaxHandshake) { *err = "hello too large"; return false; }
        Addr to;
        if (!opt_.relay_address.empty() && !opt_.relay_id.empty()) {
            if (opt_.relay_id.size() > 32) { *err = "relay_id too long"; return false; }
            if (!resolve(opt_.relay_address, opt_.relay_port, &to, err)) return false;
            relay_addr_ = to;
            use_relay_ = true;
        } else {
            if (!resolve(address, opt_.port, &to, err)) return false;
        }
        if (!sock_.open(0, err)) return false;
        uint64_t token = 0;
        while (!token) entropy::fill(&token, sizeof token);
        Peer p;
        p.id = next_id_++;
        p.addr = to;
        p.token = token;
        p.state = Peer::Connecting;
        p.hello = std::move(hello);
        p.started_us = now_us();
        p.last_connect_us = p.started_us - kConnectEveryUs;
        by_key_[{to, token}] = p.id;
        if (use_relay_) {
            NXLOG_I(opt_.log_tag, "connecting via relay %s (server id '%s', local UDP port %u, token %016llx, hello %zu bytes, giving up after %d ms)",
                    to.str().c_str(), opt_.relay_id.c_str(), static_cast<unsigned>(sock_.port()), static_cast<unsigned long long>(token),
                    p.hello.size(), opt_.connect_timeout_ms);
        } else {
            NXLOG_I(opt_.log_tag, "connecting to %s (from local UDP port %u, token %016llx, hello %zu bytes, giving up after %d ms)",
                    to.str().c_str(), static_cast<unsigned>(sock_.port()), static_cast<unsigned long long>(token), p.hello.size(),
                    opt_.connect_timeout_ms);
        }
        peers_.emplace(p.id, std::move(p));
        th_ = std::thread([this] { run(); });
        return true;
    }

    bool accept(ConnId id, std::vector<uint8_t> welcome) override {
        std::lock_guard<std::mutex> lk(mu_);
        auto it = peers_.find(id);
        if (it == peers_.end() || it->second.state != Peer::Pending || welcome.size() > kMaxHandshake) {
            NXLOG_W(opt_.log_tag, "accept of connection %u refused: %s", id,
                    it == peers_.end() ? "no such connection" : welcome.size() > kMaxHandshake ? "welcome too large" : "not waiting for an answer");
            return false;
        }
        Peer& p = it->second;
        const int64_t now = now_us();
        p.state = Peer::Open;
        p.welcome = std::move(welcome);
        p.conn = std::make_unique<Conn>(p.token, opt_, p.addr.str(), now);
        send_raw(p.addr, wire::blob_packet(wire::kAccept, p.token, p.welcome));
        NXLOG_I(opt_.log_tag, "connection %u (%s) accepted after %lld ms", id, p.addr.str().c_str(),
                static_cast<long long>((now - p.started_us) / 1000));
        return true;
    }

    bool refuse(ConnId id, uint16_t code, const std::string& text) override {
        std::lock_guard<std::mutex> lk(mu_);
        auto it = peers_.find(id);
        if (it == peers_.end() || it->second.state != Peer::Pending) return false;
        end_peer(it, Reason::Refused, code, text, wire::kRefuse);
        return true;
    }

    bool send(ConnId id, Channel ch, std::vector<uint8_t> data) override {
        std::lock_guard<std::mutex> lk(mu_);
        auto it = peers_.find(id);
        if (it == peers_.end() || it->second.state != Peer::Open) {
            limited(send_refused_, "connection " + std::to_string(id) + (it == peers_.end() ? " does not exist" : " is not open yet"),
                    "sends refused");
            return false;
        }
        std::string why;
        const size_t size = data.size();
        Conn& c = *it->second.conn;
        if (ch == Channel::Unreliable) {
            if (c.queue_unreliable(std::move(data), &why)) return true;
            NXLOG_W(opt_.log_tag, "connection %u: unreliable send refused: %s", id, why.c_str());
            return false;
        }
        if (size > kMaxMessage) {
            NXLOG_W(opt_.log_tag, "connection %u: reliable send of %zu bytes refused: over the %zu byte limit", id, size, kMaxMessage);
            return false;
        }
        if (c.queue_reliable(std::move(data), &why)) return true;
        NXLOG_W(opt_.log_tag, "connection %u: reliable send of %zu bytes refused: %s; the stream cannot skip a message, so the connection ends",
                id, size, why.c_str());
        end_peer(it, Reason::Overflow, kByeShutdown, why, wire::kBye);
        return false;
    }

    void close(ConnId id, uint16_t code, const std::string& text) override {
        std::lock_guard<std::mutex> lk(mu_);
        auto it = peers_.find(id);
        if (it != peers_.end()) end_peer(it, Reason::Closed, code, text, it->second.state == Peer::Pending ? wire::kRefuse : wire::kBye);
    }

    std::vector<Event> poll(size_t max) override {
        std::lock_guard<std::mutex> lk(mu_);
        std::vector<Event> out;
        while (!events_.empty() && out.size() < max) {
            out.push_back(std::move(events_.front()));
            events_.pop_front();
        }
        return out;
    }

    bool stats(ConnId id, Stats* out) const override {
        std::lock_guard<std::mutex> lk(mu_);
        auto it = peers_.find(id);
        if (it == peers_.end()) return false;
        if (it->second.conn) {
            *out = it->second.conn->stats(now_us());
        } else {
            *out = Stats{};
            out->peer = it->second.addr.str();
        }
        return true;
    }

    std::vector<ConnId> conns() const override {
        std::lock_guard<std::mutex> lk(mu_);
        std::vector<ConnId> v;
        for (const auto& [id, p] : peers_) v.push_back(id);
        return v;
    }

    void stop(uint16_t code, const std::string& text) override {
        if (stopping_.exchange(true)) return;
        if (th_.joinable()) th_.join();
        std::lock_guard<std::mutex> lk(mu_);
        while (!peers_.empty()) end_peer(peers_.begin(), Reason::Closed, code, text, peers_.begin()->second.state == Peer::Pending ? wire::kRefuse : wire::kBye);
        sock_.close();
        NXLOG_I(opt_.log_tag, "endpoint stopped (%s)", text.c_str());
    }

    uint16_t local_port() const override { return sock_.port(); }

private:
    struct Peer {
        ConnId id = 0;
        Addr addr;
        uint64_t token = 0;
        enum State : uint8_t { Connecting, Pending, Open } state = Connecting;
        std::unique_ptr<Conn> conn;   // Open
        std::vector<uint8_t> hello, welcome;
        int64_t started_us = 0, last_connect_us = 0;
        int64_t rx_window_us = 0;
        uint32_t rx_in_window = 0;
    };
    struct Gone {
        int64_t until_us = 0, answered_us = 0;
        std::vector<uint8_t> answer;   // the REFUSE / BYE packet repeated to its late packets
    };
    struct ConnectRate {
        int64_t window_us = 0;
        uint32_t n = 0;
    };

    std::string peer_label(const Addr& a, uint64_t token) const {
        if (use_relay_ && a == relay_addr_) {
            char buf[32];
            std::snprintf(buf, sizeof buf, "%016llx", static_cast<unsigned long long>(token));
            return "relay(" + a.str() + ")/" + buf;
        }
        return a.str();
    }

    void send_relay_register(int64_t now) {
        const std::vector<uint8_t> pkt = wire::relay_register_packet(opt_.relay_id, relay_secret_);
        if (!sock_.send_to(relay_addr_, pkt.data(), pkt.size()))
            limited(send_failed_, relay_addr_.str() + " RELAY_REGISTER", "datagrams the socket did not send");
        last_register_us_ = now;
    }

    void send_raw(const Addr& to, const std::vector<uint8_t>& p) {
        if (!sock_.send_to(to, p.data(), p.size())) limited(send_failed_, to.str() + " " + wire::kind_name(p[5]), "datagrams the socket did not send");
    }

    void limited(Limited& l, const std::string& what, const char* label) {
        ++l.count;
        l.last_what = what;
        const int64_t now = now_us();
        if (now - l.last_us < kLogEveryUs) return;
        NXLOG_I(opt_.log_tag, "%s: %llu in the last second (last: %s)", label, static_cast<unsigned long long>(l.count - l.logged), what.c_str());
        l.logged = l.count;
        l.last_us = now;
    }

    // Ends a connection: tells the peer (answer kind REFUSE / BYE, 0: nothing), logs, queues its Disconnected event, remembers its
    // goodbye for late packets. Holds mu_.
    void end_peer(std::map<ConnId, Peer>::iterator it, Reason reason, uint16_t code, const std::string& text, uint8_t answer) {
        Peer& p = it->second;
        const int64_t now = now_us();
        const size_t dropped = p.conn ? p.conn->pending_bytes() : 0;
        Gone g;
        g.until_us = now + kGoneUs;
        g.answered_us = now;
        if (answer) {
            g.answer = wire::reason_packet(answer, p.token, code, text);
            send_raw(p.addr, g.answer);
            send_raw(p.addr, g.answer);   // twice: a lost goodbye leaves the peer to its timeout
        }
        NXLOG_I(opt_.log_tag, "connection %u (%s, token %016llx) ended after %.1f s: %s (code %u: %s)%s%s", p.id, p.addr.str().c_str(),
                static_cast<unsigned long long>(p.token), static_cast<double>(now - p.started_us) / 1e6, reason_name(reason),
                static_cast<unsigned>(code), text.c_str(), dropped ? ", reliable bytes dropped: " : "",
                dropped ? std::to_string(dropped).c_str() : "");
        Event e;
        e.kind = Event::Disconnected;
        e.conn = p.id;
        e.reason = reason;
        e.code = code;
        e.text = text;
        e.peer = p.addr.str();
        events_.push_back(std::move(e));
        const Key k{p.addr, p.token};
        by_key_.erase(k);
        if (server_ && answer) gone_[k] = std::move(g);
        peers_.erase(it);
    }

    void push_message(ConnId id, const Peer& p, Channel ch, std::vector<uint8_t>&& data) {
        Event e;
        e.kind = Event::Message;
        e.conn = id;
        e.channel = ch;
        e.data = std::move(data);
        e.peer = p.addr.str();
        events_.push_back(std::move(e));
    }

    bool connect_allowed(const Addr& from, uint64_t token, int64_t now) {
        // Through a relay every client shares the relay's source address, so key the connect rate limit on the client's token
        // instead of the relay IP; direct UDP connections keep per-IP rate limiting.
        ConnectRate& r = (use_relay_ && from == relay_addr_) ? connect_rate_token_[token] : connect_rate_[from.ip];
        if (now - r.window_us >= 1000000) {
            r.window_us = now;
            r.n = 0;
        }
        return ++r.n <= opt_.connects_per_s;
    }

    void on_connect(const Addr& from, uint64_t token, const uint8_t* body, size_t n, int64_t now) {
        const Key k{from, token};
        if (auto g = gone_.find(k); g != gone_.end()) {   // a finished connection still asking: its answer again
            if (now - g->second.answered_us >= kAnswerEveryUs) {
                send_raw(from, g->second.answer);
                g->second.answered_us = now;
            }
            return;
        }
        if (!connect_allowed(from, token, now)) {
            limited(connect_flood_, from.str() + " over " + std::to_string(opt_.connects_per_s) + "/s", "CONNECTs dropped (rate limit)");
            return;
        }
        std::vector<uint8_t> hello;
        if (!wire::read_blob(body, n, &hello)) {
            limited(bad_packets_, from.str() + " CONNECT with a malformed hello", "malformed packets dropped");
            return;
        }
        if (peers_.size() >= opt_.max_conns) {
            NXLOG_I(opt_.log_tag, "CONNECT from %s refused: %zu connections, the limit", from.str().c_str(), peers_.size());
            Gone g;
            g.until_us = now + kGoneUs;
            g.answered_us = now;
            g.answer = wire::reason_packet(wire::kRefuse, token, kRefuseFull, "server full");
            send_raw(from, g.answer);
            gone_[k] = std::move(g);
            return;
        }
        Peer p;
        p.id = next_id_++;
        if (!p.id) p.id = next_id_++;
        p.addr = from;
        p.token = token;
        p.state = Peer::Pending;
        p.started_us = now;
        by_key_[k] = p.id;
        NXLOG_I(opt_.log_tag, "connection %u: CONNECT from %s (token %016llx, hello %zu bytes): waiting for the game's answer (at most %d ms)",
                p.id, from.str().c_str(), static_cast<unsigned long long>(token), hello.size(), kDecisionMs);
        Event e;
        e.kind = Event::ConnectRequest;
        e.conn = p.id;
        e.data = std::move(hello);
        e.peer = peer_label(from, token);
        events_.push_back(std::move(e));
        peers_.emplace(p.id, std::move(p));
    }

    void on_datagram(const Addr& from, const uint8_t* d, size_t n, int64_t now) {
        if (use_relay_ && server_ && from == relay_addr_) {
            uint8_t st = 0;
            if (wire::read_relay_registered(d, n, &st)) {
                if (st == wire::kRelayOk) {
                    if (!relay_acked_) {
                        relay_acked_ = true;
                        NXLOG_I(opt_.log_tag, "relay: %s registered server id '%s'", relay_addr_.str().c_str(), opt_.relay_id.c_str());
                    }
                } else {
                    NXLOG_W(opt_.log_tag, "relay: %s rejected server id '%s' (status %u)", relay_addr_.str().c_str(), opt_.relay_id.c_str(),
                            static_cast<unsigned>(st));
                }
                return;
            }
        }
        wire::Header h;
        const char* why = "";
        if (n > kMaxPacket) {
            limited(bad_packets_, from.str() + " datagram over " + std::to_string(kMaxPacket) + " bytes", "malformed packets dropped");
            return;
        }
        if (!wire::get_header(d, n, &h, &why)) {
            limited(bad_packets_, from.str() + " " + why, "malformed packets dropped");
            return;
        }
        const uint8_t* body = d + wire::kHeader;
        const size_t bn = n - wire::kHeader;
        const Key k{from, h.token};
        auto ki = by_key_.find(k);
        if (ki == by_key_.end()) {
            if (server_ && h.kind == wire::kConnect) return on_connect(from, h.token, body, bn, now);
            if (auto g = gone_.find(k); g != gone_.end()) {
                if (now - g->second.answered_us >= kAnswerEveryUs) {
                    send_raw(from, g->second.answer);
                    g->second.answered_us = now;
                }
                return;
            }
            limited(unknown_, from.str() + " " + wire::kind_name(h.kind), "packets of no connection dropped");
            if (server_ && h.kind != wire::kBye) {   // a peer we forgot (server restart): tell it, so it does not wait for its timeout
                Gone g;
                g.until_us = now + kGoneUs;
                g.answered_us = now;
                g.answer = wire::reason_packet(wire::kBye, h.token, kByeUnknownConnection, "unknown connection (the server may have restarted)");
                send_raw(from, g.answer);
                gone_[k] = std::move(g);
            }
            return;
        }
        auto it = peers_.find(ki->second);
        Peer& p = it->second;
        if (h.kind == wire::kBye || h.kind == wire::kRefuse) {
            uint16_t code = 0;
            std::string text;
            if (!wire::read_reason(body, bn, &code, &text)) text = "(malformed reason)";
            const Reason r = h.kind == wire::kRefuse ? Reason::Refused : Reason::PeerClosed;
            if (h.kind == wire::kRefuse && (server_ || p.state != Peer::Connecting)) {
                limited(bad_packets_, from.str() + " REFUSE out of place", "malformed packets dropped");
                return;
            }
            return end_peer(it, r, code, text, 0);
        }
        if (h.kind == wire::kConnect) {
            if (server_ && p.state == Peer::Open) send_raw(from, wire::blob_packet(wire::kAccept, p.token, p.welcome));   // our ACCEPT was lost
            return;   // Pending: the game has not answered yet
        }
        if (h.kind == wire::kAccept) {
            if (server_ || p.state != Peer::Connecting) return;   // a repeated ACCEPT
            std::vector<uint8_t> welcome;
            if (!wire::read_blob(body, bn, &welcome)) {
                limited(bad_packets_, from.str() + " ACCEPT with a malformed welcome", "malformed packets dropped");
                return;
            }
            p.state = Peer::Open;
            p.conn = std::make_unique<Conn>(p.token, opt_, p.addr.str(), now);
            NXLOG_I(opt_.log_tag, "connected to %s after %lld ms (welcome %zu bytes)", from.str().c_str(),
                    static_cast<long long>((now - p.started_us) / 1000), welcome.size());
            Event e;
            e.kind = Event::Connected;
            e.conn = p.id;
            e.data = std::move(welcome);
            e.peer = from.str();
            events_.push_back(std::move(e));
            return;
        }
        if (p.state != Peer::Open) {
            limited(unknown_, from.str() + " " + wire::kind_name(h.kind) + " before the handshake ended", "packets of no connection dropped");
            return;
        }
        Conn& c = *p.conn;
        if (now - p.rx_window_us >= 1000000) {
            p.rx_window_us = now;
            p.rx_in_window = 0;
        }
        if (++p.rx_in_window > opt_.recv_packets_per_s) {
            c.note_rate_drop();
            return;
        }
        c.note_rx(n, now);
        std::vector<Conn::Delivered> got;
        Conn::Fail fail;
        c.on_packet(h.kind, body, bn, now, [&](const std::vector<uint8_t>& pk) { send_raw(p.addr, pk); }, &got, &fail);
        for (Conn::Delivered& m : got) push_message(p.id, p, m.channel, std::move(m.data));
        if (fail.failed) end_peer(it, fail.reason, kByeShutdown, fail.text, wire::kBye);
    }

    void timers(int64_t now) {
        if (server_ && use_relay_ && now - last_register_us_ >= kRelayRegisterEveryUs) {
            send_relay_register(now);
        }
        for (auto it = peers_.begin(); it != peers_.end();) {
            auto cur = it++;
            Peer& p = cur->second;
            if (p.state == Peer::Connecting) {
                if (now - p.started_us > int64_t{opt_.connect_timeout_ms} * 1000) {
                    end_peer(cur, Reason::NoAnswer, 0, "no answer from " + p.addr.str() + " in " + std::to_string(opt_.connect_timeout_ms) +
                             " ms (is the server running, the port open and forwarded?)", wire::kBye);
                } else if (now - p.last_connect_us >= kConnectEveryUs) {
                    if (use_relay_) {
                        const std::vector<uint8_t> route = wire::relay_route_packet(p.token, opt_.relay_id);
                        if (!sock_.send_to(p.addr, route.data(), route.size()))
                            limited(send_failed_, p.addr.str() + " RELAY_ROUTE", "datagrams the socket did not send");
                    }
                    send_raw(p.addr, wire::blob_packet(wire::kConnect, p.token, p.hello));
                    p.last_connect_us = now;
                }
                continue;
            }
            if (p.state == Peer::Pending) {
                if (now - p.started_us > int64_t{kDecisionMs} * 1000)
                    end_peer(cur, Reason::Refused, kRefuseNoDecision, "the server did not answer the handshake in time", wire::kRefuse);
                continue;
            }
            Conn::Fail fail;
            p.conn->tick(now, [&](const std::vector<uint8_t>& pk) { send_raw(p.addr, pk); }, &fail);
            if (fail.failed) end_peer(cur, fail.reason, kByeShutdown, fail.text, wire::kBye);
        }
        for (auto g = gone_.begin(); g != gone_.end();) g = g->second.until_us < now ? gone_.erase(g) : std::next(g);
        if (connect_rate_.size() > 1024) connect_rate_.clear();   // many sources: forget the windows rather than grow
        if (connect_rate_token_.size() > 1024) connect_rate_token_.clear();
    }

    void run() {
        std::vector<uint8_t> buf(kMaxPacket + 1);
        while (!stopping_.load(std::memory_order_relaxed)) {
            sock_.wait(kPumpWaitMs);
            const int64_t now = now_us();
            std::lock_guard<std::mutex> lk(mu_);
            for (size_t i = 0; i < kBatch; ++i) {
                Addr from;
                const int k = sock_.recv_from(buf.data(), kMaxPacket, &from);
                if (k <= 0) {
                    if (k < 0) limited(socket_errors_, "recvfrom failed", "socket errors");
                    break;
                }
                on_datagram(from, buf.data(), static_cast<size_t>(k), now);
            }
            timers(now);
        }
    }

    const bool server_;
    const Options opt_;
    bool use_relay_ = false;
    bool relay_acked_ = false;
    Addr relay_addr_{};
    uint8_t relay_secret_[16] = {};
    int64_t last_register_us_ = 0;
    UdpSocket sock_;
    std::thread th_;
    std::atomic<bool> stopping_{false};
    mutable std::mutex mu_;
    std::map<ConnId, Peer> peers_;
    std::map<Key, ConnId> by_key_;
    std::map<Key, Gone> gone_;
    std::map<uint32_t, ConnectRate> connect_rate_;
    std::map<uint64_t, ConnectRate> connect_rate_token_;
    std::deque<Event> events_;
    ConnId next_id_ = 1;
    Limited send_refused_, send_failed_, connect_flood_, bad_packets_, unknown_, socket_errors_;
};

}  // namespace

std::unique_ptr<Endpoint> Endpoint::listen(const Options& opt, std::string* err) {
    auto e = std::make_unique<EndpointImpl>(true, opt);
    if (!e->start_server(err)) return nullptr;
    return e;
}

std::unique_ptr<Endpoint> Endpoint::connect(const std::string& address, std::vector<uint8_t> hello, const Options& opt, std::string* err) {
    auto e = std::make_unique<EndpointImpl>(false, opt);
    if (!e->start_client(address, std::move(hello), err)) return nullptr;
    return e;
}

}  // namespace nxrt::world_link
