// SPDX-License-Identifier: GPL-3.0-or-later
// One world link connection's channels once the handshake is done (design: nxrt/world_link.h, layout: world_link_wire.h): the reliable
// ordered channel (fragments, window, acknowledgements, resends), the unreliable channel, pings and round trip, the send budget and
// the connection's counters. No sockets and no locks: the endpoint's pump thread owns every Conn and hands it packets and the time.
#pragma once
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <string>
#include <vector>

#include "nxrt/world_link.h"

namespace nxrt::world_link {

class Conn {
public:
    using Sink = std::function<void(const std::vector<uint8_t>&)>;   // one datagram out
    struct Delivered {
        Channel channel;
        std::vector<uint8_t> data;
    };
    // Why the connection must end (tick / on_packet set it); ok while reason is unset.
    struct Fail {
        bool failed = false;
        Reason reason = Reason::Closed;
        std::string text;
    };

    Conn(uint64_t token, const Options& opt, std::string peer, int64_t now_us);

    // Queues a reliable message / an unreliable datagram. False with *why when it is refused.
    bool queue_reliable(std::vector<uint8_t>&& msg, std::string* why);
    bool queue_unreliable(std::vector<uint8_t>&& data, std::string* why);
    // A DATA / ACK / UNREL / PING / PONG body from the peer. Messages that are now complete go to *out, in order.
    void on_packet(uint8_t kind, const uint8_t* body, size_t n, int64_t now_us, const Sink& send, std::vector<Delivered>* out, Fail* fail);
    // Sends what is due (acks, pings, resends, new fragments, unreliable datagrams) within the budget and checks the timers.
    void tick(int64_t now_us, const Sink& send, Fail* fail);
    // Bytes of reliable data still waiting or in flight (for a log line when the connection is dropped).
    size_t pending_bytes() const;
    Stats stats(int64_t now_us) const;
    void note_rate_drop() { ++dropped_rate_rx_; }   // the endpoint's receive limit dropped a packet of ours
    void note_malformed() { ++malformed_; }
    void note_rx(size_t bytes, int64_t now_us);     // every datagram of ours that the endpoint read (liveness, counters)
    const std::string& peer() const { return peer_; }

private:
    struct Frame {
        std::vector<uint8_t> tail;   // flags + (total) + fragment bytes: what follows the ack block
        int64_t first_us = 0, last_us = 0, due_us = 0;
        uint32_t tries = 0;
        bool fast_done = false;
    };
    void send_counted(const std::vector<uint8_t>& p, int64_t now_us, const Sink& send);
    std::vector<uint8_t> data_packet(uint32_t seq, const Frame& f) const;
    void put_ack_block(std::vector<uint8_t>& b) const;
    void on_ack(uint32_t ack, uint64_t sack, int64_t now_us);
    void on_data(const uint8_t* body, size_t n, std::vector<Delivered>* out, Fail* fail);
    void consume(const std::vector<uint8_t>& tail, std::vector<Delivered>* out, Fail* fail);
    bool next_fragment(Frame* f);   // cuts the next fragment of the queued messages; false when none is queued
    void rtt_sample(double ms);
    int64_t rto_us() const;
    bool spend(size_t bytes, int64_t now_us);   // the send budget: false when it is empty
    void roll_rates(int64_t now_us);
    void log_drops(int64_t now_us);

    const Options opt_;
    const uint64_t token_;
    const std::string peer_;

    // send side, reliable
    std::deque<std::vector<uint8_t>> queue_;   // whole messages not yet cut
    size_t queue_off_ = 0;                     // bytes of queue_.front() already cut into fragments
    size_t queued_bytes_ = 0;                  // uncut bytes in queue_
    std::map<uint32_t, Frame> flight_;         // by seq
    size_t flight_bytes_ = 0;
    uint32_t next_seq_ = 1;
    // send side, unreliable
    std::deque<std::vector<uint8_t>> unrel_q_;
    uint32_t unrel_seq_ = 0;
    // receive side
    uint32_t rx_next_ = 1;
    std::map<uint32_t, std::vector<uint8_t>> early_;   // by seq: tails that arrived ahead of rx_next_
    std::vector<uint8_t> assembly_;
    uint32_t assembly_total_ = 0;
    bool assembling_ = false;
    bool ack_due_ = false;
    uint32_t unrel_rx_newest_ = 0;
    bool unrel_rx_any_ = false;
    // liveness and round trip
    int64_t last_rx_us_, last_ping_us_ = 0;
    uint32_t ping_id_ = 0;
    double srtt_ms_ = 0, rttvar_ms_ = 0, rtt_min_ms_ = 0;
    bool rtt_any_ = false;
    // send budget (token bucket in bytes)
    double budget_ = 0;
    int64_t budget_us_;
    // counters
    uint64_t tx_bytes_ = 0, rx_bytes_ = 0, tx_packets_ = 0, rx_packets_ = 0;
    uint64_t resent_ = 0, duplicates_ = 0, stale_unrel_ = 0, dropped_rate_tx_ = 0, dropped_rate_rx_ = 0, malformed_ = 0;
    uint64_t messages_tx_ = 0, messages_rx_ = 0, out_of_window_ = 0;
    int64_t rate_us_;
    uint64_t rate_tx0_ = 0, rate_rx0_ = 0, tx_bps_ = 0, rx_bps_ = 0;
    // rate-limited drop lines: counts since the last line
    int64_t drop_log_us_ = 0;
    uint64_t logged_rate_tx_ = 0, logged_rate_rx_ = 0, logged_stale_ = 0, logged_oow_ = 0, logged_malformed_ = 0;
};

}  // namespace nxrt::world_link
