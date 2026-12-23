// SPDX-License-Identifier: GPL-3.0-or-later
// The world link: a client-server connection over UDP for a game layer that runs one authoritative process (a server) and clients that
// connect to its ip:port directly. Game-independent: payloads are bytes; the handshake contents, message kinds and what they mean are
// the game layer's. Implemented by net/world_link.cpp (endpoint, pump thread), net/world_link_conn.cpp (one connection's channels),
// net/world_link_socket.cpp (the UDP socket) with the wire layout in net/world_link_wire.h. Shares nothing with Link Play / LDN or the
// co-op channel.
//
// Design
//   Connection  The client picks a random 64-bit token and sends CONNECT (its hello bytes) every 250 ms until the server answers.
//               The server hands the hello to the game layer as a ConnectRequest; the layer answers accept() (welcome bytes) or
//               refuse() (a code and a text). A request the layer does not answer within kDecisionMs is refused by the transport and
//               logged. Every packet of the connection carries the token; the server knows a connection by (address, token).
//   Reliable    One ordered channel: messages up to kMaxMessage, cut into fragments that fit one datagram (kMaxPacket), sent with
//               sequence numbers, at most kWindow unacknowledged. The receiver keeps frames that arrive early and acknowledges
//               cumulatively plus a 64-bit selective map, so only holes are resent: on a timer from the measured round trip
//               (doubling per try, capped at 2 s), or at once when three later frames are known to have arrived. Messages arrive
//               exactly once, in order, while the connection lives.
//   Unreliable  Datagrams up to kMaxUnreliable bytes, no resend; one older than the newest already delivered is dropped (positions:
//               the newest wins). Dropped when the send budget is empty.
//   Liveness    PING every keepalive_ms (the round trip is measured from its PONG; data acks also give samples). No packet from the
//               peer for timeout_ms: the connection is over (TimedOut). A frame unacknowledged for stall_ms: over (Stalled).
//   Limits      Send: a token bucket per connection (send_bytes_per_s); reliable data waits for budget, unreliable is dropped.
//               Receive: packets per second per connection and CONNECTs per second per address; the excess is dropped. Every
//               refusal, drop and timeout is logged with its reason; floods are logged once a second with counts.
//   Threads     Every call is thread-safe and returns at once. One pump thread per endpoint does every socket call; events wait in
//               one queue until poll() (once a frame, say).
//   Events      Every connection id the layer sees (a ConnectRequest, or the client's own connection) ends with exactly one
//               Disconnected event, also after refuse() and close(); no Message of it follows that event.
#pragma once
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace nxrt::world_link {

constexpr size_t kMaxPacket = 1200;                      // every datagram, headers included: fits the usual internet path MTU
constexpr size_t kMaxMessage = size_t{64} << 20;         // largest reliable message
constexpr size_t kMaxUnreliable = 1100;                  // largest unreliable payload
constexpr size_t kMaxHandshake = 1100;                   // hello / welcome bytes
constexpr int kDecisionMs = 10000;                       // the server layer's time to accept or refuse a ConnectRequest
using ConnId = uint32_t;                                  // 0 = none

enum class Channel : uint8_t { Reliable, Unreliable };

// Why a connection ended. code/text carry the peer's (Refused, PeerClosed) or our own (Closed) reason.
enum class Reason : uint8_t {
    Closed,       // we closed it (close() or stop())
    PeerClosed,   // the peer said goodbye
    Refused,      // the server refused the handshake
    NoAnswer,     // connecting: no answer from the server within connect_timeout_ms
    TimedOut,     // nothing from the peer for timeout_ms
    Stalled,      // a reliable frame unacknowledged for stall_ms
    Protocol,     // the peer broke the protocol (a corrupt reliable stream)
    Overflow,     // more reliable data queued than max_queued_bytes
};
const char* reason_name(Reason r);

struct Event {
    enum Kind : uint8_t { ConnectRequest, Connected, Disconnected, Message } kind = Message;
    ConnId conn = 0;
    Channel channel = Channel::Reliable;   // Message
    std::vector<uint8_t> data;             // Message; ConnectRequest: the hello; Connected (client): the welcome
    Reason reason = Reason::Closed;        // Disconnected
    uint16_t code = 0;                     // Disconnected: the refuse / goodbye code
    std::string text;                      // Disconnected: the refuse / goodbye text
    std::string peer;                      // the peer's address, "1.2.3.4:5678"
};

struct Options {
    const char* log_tag = "wlink";
    uint16_t port = 0;                         // listen: the port to bind (0.0.0.0); connect: the default when the address has none
    size_t max_conns = 8;                      // listen: connections, pending ones included; more are refused (code kRefuseFull)
    int connect_timeout_ms = 5000;
    int keepalive_ms = 1000;
    int timeout_ms = 10000;
    int stall_ms = 15000;
    uint64_t send_bytes_per_s = 32ull << 20;   // per connection
    uint32_t recv_packets_per_s = 8000;        // per connection (a 3.5 MB blob is ~3,000 packets)
    uint32_t connects_per_s = 10;              // per address
    size_t max_queued_bytes = size_t{256} << 20;   // reliable bytes waiting to be sent, per connection
    // Optional UDP relay (T1-TRANSPORT.md 2.2): server registers `relay_id` every 5 s; client sends ROUTE + CONNECT through the relay.
    std::string relay_address;                 // "host[:port]"; empty = direct UDP
    std::string relay_id;                      // 1..32 ASCII [A-Za-z0-9_-]
    uint16_t relay_port = 47621;               // default port when relay_address names none
};

// Codes the transport itself refuses or closes with (the game layer's own codes start at 0x100).
enum : uint16_t { kRefuseFull = 1, kRefuseNoDecision = 2, kByeUnknownConnection = 3, kByeShutdown = 4 };

struct Stats {
    std::string peer;
    bool open = false;               // the handshake is done
    double rtt_ms = 0, rtt_min_ms = 0, rtt_var_ms = 0;   // smoothed, lowest seen, variation (0 before the first sample)
    uint64_t tx_bytes = 0, rx_bytes = 0, tx_packets = 0, rx_packets = 0;
    uint64_t tx_bps = 0, rx_bps = 0;  // bytes in the last full second
    uint64_t resent = 0, duplicates = 0, stale_unreliable = 0, dropped_rate_tx = 0, dropped_rate_rx = 0, malformed = 0;
    uint64_t messages_tx = 0, messages_rx = 0;
    size_t queued_bytes = 0, in_flight = 0;
    double idle_ms = 0;              // since the last packet from the peer
};

class Endpoint {
public:
    // A server endpoint on opt.port. Null with *err when the port cannot be bound.
    static std::unique_ptr<Endpoint> listen(const Options& opt, std::string* err);
    // A client endpoint connecting to "host:port" (IPv4 or a name; no port: opt.port) with `hello` (at most kMaxHandshake bytes).
    // Null with *err when the address does not resolve or no socket opens; otherwise events say how it goes.
    static std::unique_ptr<Endpoint> connect(const std::string& address, std::vector<uint8_t> hello, const Options& opt, std::string* err);

    virtual ~Endpoint() = default;   // stop(kByeShutdown, "shutting down") when still running
    // Server: answer a ConnectRequest. welcome: at most kMaxHandshake bytes. False when conn is not waiting for an answer.
    virtual bool accept(ConnId conn, std::vector<uint8_t> welcome) = 0;
    virtual bool refuse(ConnId conn, uint16_t code, const std::string& text) = 0;
    // Queues a message. False (logged) when conn is not open, the message is too large, or the queue is full.
    virtual bool send(ConnId conn, Channel ch, std::vector<uint8_t> data) = 0;
    // Says goodbye (code, text) and drops conn; a Disconnected (Closed) event follows.
    virtual void close(ConnId conn, uint16_t code, const std::string& text) = 0;
    // Removes and returns at most max events, oldest first.
    virtual std::vector<Event> poll(size_t max = 256) = 0;
    virtual bool stats(ConnId conn, Stats* out) const = 0;
    virtual std::vector<ConnId> conns() const = 0;   // open and pending
    // Goodbye to every connection, then the socket closes and the thread ends. Idempotent.
    virtual void stop(uint16_t code, const std::string& text) = 0;
    virtual uint16_t local_port() const = 0;
};

}  // namespace nxrt::world_link
