// SPDX-License-Identifier: GPL-3.0-or-later
// net/world_link_conn.h: one connection's channels. Sequence comparisons are serial (int32 of the difference), so a long session that
// wraps the 32-bit counters keeps its order.
#include "world_link_conn.h"

#include <algorithm>
#include <cmath>
#include <utility>

#include "nxrt/log.h"
#include "world_link_wire.h"

namespace nxrt::world_link {
namespace {

constexpr int64_t kFirstRtoUs = 250000;   // before the first round-trip sample
constexpr int64_t kMinRtoUs = 30000;
constexpr int64_t kMaxRtoUs = 2000000;
constexpr int64_t kDropLogUs = 1000000;   // drop counters: one line a second at most
constexpr size_t kMaxUnrelQueue = 256;    // unreliable datagrams waiting for the next tick; older ones go first

bool before(uint32_t a, uint32_t b) { return static_cast<int32_t>(a - b) < 0; }
double ms(int64_t us) { return static_cast<double>(us) / 1000.0; }

}  // namespace

Conn::Conn(uint64_t token, const Options& opt, std::string peer, int64_t now_us)
    : opt_(opt), token_(token), peer_(std::move(peer)), last_rx_us_(now_us), budget_us_(now_us), rate_us_(now_us) {
    last_ping_us_ = now_us - opt_.keepalive_ms * 1000;   // the first ping goes out at the first tick: a round trip from the start
    drop_log_us_ = now_us;
}

bool Conn::queue_reliable(std::vector<uint8_t>&& msg, std::string* why) {
    if (msg.size() > kMaxMessage) {
        *why = "message of " + std::to_string(msg.size()) + " bytes is over the " + std::to_string(kMaxMessage) + " byte limit";
        return false;
    }
    if (pending_bytes() + msg.size() > opt_.max_queued_bytes) {
        *why = "reliable queue full (" + std::to_string(pending_bytes()) + " bytes waiting, limit " + std::to_string(opt_.max_queued_bytes) + ")";
        return false;
    }
    queued_bytes_ += msg.size();
    queue_.push_back(std::move(msg));
    return true;
}

bool Conn::queue_unreliable(std::vector<uint8_t>&& data, std::string* why) {
    if (data.size() > kMaxUnreliable) {
        *why = "unreliable datagram of " + std::to_string(data.size()) + " bytes is over the " + std::to_string(kMaxUnreliable) + " byte limit";
        return false;
    }
    if (unrel_q_.size() >= kMaxUnrelQueue) {
        unrel_q_.pop_front();
        ++dropped_rate_tx_;
    }
    unrel_q_.push_back(std::move(data));
    return true;
}

size_t Conn::pending_bytes() const { return queued_bytes_ + flight_bytes_; }

void Conn::note_rx(size_t bytes, int64_t now_us) {
    last_rx_us_ = now_us;
    rx_bytes_ += bytes;
    ++rx_packets_;
}

void Conn::send_counted(const std::vector<uint8_t>& p, int64_t, const Sink& send) {
    send(p);
    tx_bytes_ += p.size();
    ++tx_packets_;
}

bool Conn::spend(size_t bytes, int64_t) {
    if (budget_ <= 0) return false;   // may go below zero by one packet: the bucket evens it out
    budget_ -= static_cast<double>(bytes);
    return true;
}

void Conn::put_ack_block(std::vector<uint8_t>& b) const {
    uint64_t sack = 0;
    for (const auto& [seq, tail] : early_) {
        const uint32_t d = seq - rx_next_ - 1;
        if (d < 64) sack |= uint64_t{1} << d;
    }
    const size_t at = b.size();
    b.resize(at + wire::kAckBlock);
    wire::put32(b.data() + at, rx_next_);
    wire::put64(b.data() + at + 4, sack);
}

std::vector<uint8_t> Conn::data_packet(uint32_t seq, const Frame& f) const {
    std::vector<uint8_t> b = wire::packet(wire::kData, token_, wire::kDataHead + f.tail.size());
    const size_t at = b.size();
    b.resize(at + 4);
    wire::put32(b.data() + at, seq);
    put_ack_block(b);
    b.insert(b.end(), f.tail.begin(), f.tail.end());
    return b;
}

bool Conn::next_fragment(Frame* f) {
    if (queue_.empty()) return false;
    std::vector<uint8_t>& msg = queue_.front();
    const bool first = queue_off_ == 0;
    const size_t take = std::min(wire::kFragmentMax, msg.size() - queue_off_);
    f->tail.clear();
    f->tail.reserve(1 + wire::kFirstHead + take);
    f->tail.push_back(first ? wire::kFlagFirst : 0);
    if (first) {
        f->tail.resize(1 + wire::kFirstHead);
        wire::put32(f->tail.data() + 1, static_cast<uint32_t>(msg.size()));
        ++messages_tx_;
    }
    f->tail.insert(f->tail.end(), msg.begin() + static_cast<std::ptrdiff_t>(queue_off_),
                   msg.begin() + static_cast<std::ptrdiff_t>(queue_off_ + take));
    queue_off_ += take;
    queued_bytes_ -= take;
    if (queue_off_ == msg.size()) {
        queue_.pop_front();
        queue_off_ = 0;
    }
    return true;
}

int64_t Conn::rto_us() const {
    if (!rtt_any_) return kFirstRtoUs;
    const double r = srtt_ms_ + std::max(4.0 * rttvar_ms_, 10.0);
    return std::clamp(static_cast<int64_t>(r * 1000.0), kMinRtoUs, kMaxRtoUs);
}

void Conn::rtt_sample(double m) {
    if (m < 0) return;
    if (!rtt_any_) {
        srtt_ms_ = m;
        rttvar_ms_ = m / 2;
        rtt_min_ms_ = m;
        rtt_any_ = true;
        return;
    }
    rttvar_ms_ = 0.75 * rttvar_ms_ + 0.25 * std::fabs(srtt_ms_ - m);
    srtt_ms_ = 0.875 * srtt_ms_ + 0.125 * m;
    rtt_min_ms_ = std::min(rtt_min_ms_, m);
}

void Conn::on_ack(uint32_t ack, uint64_t sack, int64_t now_us) {
    auto drop = [&](std::map<uint32_t, Frame>::iterator it) {
        if (it->second.tries == 1) rtt_sample(ms(now_us - it->second.first_us));   // Karn: a resent frame's ack says nothing of the trip
        flight_bytes_ -= it->second.tail.size();
        return flight_.erase(it);
    };
    for (auto it = flight_.begin(); it != flight_.end() && before(it->first, ack);) it = drop(it);
    if (!sack) return;
    uint32_t highest = ack;
    int later = 0;
    for (uint32_t i = 0; i < 64; ++i) {
        if (!(sack & (uint64_t{1} << i))) continue;
        const uint32_t seq = ack + 1 + i;
        highest = seq;
        ++later;
        auto it = flight_.find(seq);
        if (it != flight_.end()) drop(it);
    }
    // three later frames arrived: the holes before them are lost, not late; resend each once now rather than on its timer
    if (later < 3) return;
    for (auto& [seq, f] : flight_) {
        if (!before(seq, highest)) break;
        if (!f.fast_done && f.tries > 0) {
            f.fast_done = true;
            f.due_us = now_us;
        }
    }
}

void Conn::consume(const std::vector<uint8_t>& tail, std::vector<Delivered>* out, Fail* fail) {
    if (tail.empty()) {
        *fail = {true, Reason::Protocol, "an empty reliable frame"};
        return;
    }
    size_t at = 1;
    if (tail[0] & wire::kFlagFirst) {
        if (assembling_) {
            *fail = {true, Reason::Protocol, "a message began inside another (" + std::to_string(assembly_.size()) + " of " +
                                                 std::to_string(assembly_total_) + " bytes had arrived)"};
            return;
        }
        if (tail.size() < 1 + wire::kFirstHead) {
            *fail = {true, Reason::Protocol, "a first fragment without its size"};
            return;
        }
        assembly_total_ = wire::get32(tail.data() + 1);
        if (assembly_total_ > kMaxMessage) {
            *fail = {true, Reason::Protocol, "a message of " + std::to_string(assembly_total_) + " bytes, over the limit"};
            return;
        }
        assembly_.clear();
        assembly_.reserve(assembly_total_);
        assembling_ = true;
        at = 1 + wire::kFirstHead;
    } else if (!assembling_) {
        *fail = {true, Reason::Protocol, "a fragment with no message begun"};
        return;
    }
    assembly_.insert(assembly_.end(), tail.begin() + static_cast<std::ptrdiff_t>(at), tail.end());
    if (assembly_.size() > assembly_total_) {
        *fail = {true, Reason::Protocol, "a message longer than its size (" + std::to_string(assembly_.size()) + " > " +
                                             std::to_string(assembly_total_) + ")"};
        return;
    }
    if (assembly_.size() == assembly_total_) {
        out->push_back({Channel::Reliable, std::move(assembly_)});
        assembly_ = {};
        assembling_ = false;
        ++messages_rx_;
    }
}

void Conn::on_data(const uint8_t* body, size_t n, std::vector<Delivered>* out, Fail* fail) {
    const uint32_t seq = wire::get32(body);
    ack_due_ = true;   // every DATA is answered, duplicates too (the peer's ack for it was lost)
    if (before(seq, rx_next_)) {
        ++duplicates_;
        return;
    }
    if (seq - rx_next_ >= wire::kWindow) {
        ++out_of_window_;
        return;
    }
    std::vector<uint8_t> tail(body + 4 + wire::kAckBlock, body + n);
    if (seq != rx_next_) {
        if (!early_.emplace(seq, std::move(tail)).second) ++duplicates_;
        return;
    }
    consume(tail, out, fail);
    ++rx_next_;
    for (auto it = early_.find(rx_next_); it != early_.end() && !fail->failed; it = early_.find(rx_next_)) {
        consume(it->second, out, fail);
        early_.erase(it);
        ++rx_next_;
    }
}

void Conn::on_packet(uint8_t kind, const uint8_t* body, size_t n, int64_t now_us, const Sink& send, std::vector<Delivered>* out, Fail* fail) {
    switch (kind) {
        case wire::kData:
            if (n < wire::kDataHead) { ++malformed_; return; }
            on_ack(wire::get32(body + 4), wire::get64(body + 8), now_us);
            on_data(body, n, out, fail);
            return;
        case wire::kAck:
            if (n != wire::kAckBlock) { ++malformed_; return; }
            on_ack(wire::get32(body), wire::get64(body + 4), now_us);
            return;
        case wire::kUnrel: {
            if (n < 4) { ++malformed_; return; }
            const uint32_t seq = wire::get32(body);
            if (unrel_rx_any_ && !before(unrel_rx_newest_, seq)) {   // older than (or the same as) one already delivered
                ++stale_unrel_;
                return;
            }
            unrel_rx_any_ = true;
            unrel_rx_newest_ = seq;
            out->push_back({Channel::Unreliable, std::vector<uint8_t>(body + 4, body + n)});
            ++messages_rx_;
            return;
        }
        case wire::kPing: {
            if (n != 12) { ++malformed_; return; }
            std::vector<uint8_t> p = wire::packet(wire::kPong, token_, 12);
            p.insert(p.end(), body, body + 12);
            send_counted(p, now_us, send);   // outside the budget: a round trip must not wait behind a large message
            return;
        }
        case wire::kPong: {
            if (n != 12) { ++malformed_; return; }
            const int64_t t = static_cast<int64_t>(wire::get64(body + 4));
            if (t <= now_us) rtt_sample(ms(now_us - t));
            return;
        }
        default: ++malformed_; return;
    }
}

void Conn::roll_rates(int64_t now_us) {
    if (now_us - rate_us_ < 1000000) return;
    const double secs = static_cast<double>(now_us - rate_us_) / 1e6;
    tx_bps_ = static_cast<uint64_t>(static_cast<double>(tx_bytes_ - rate_tx0_) / secs);
    rx_bps_ = static_cast<uint64_t>(static_cast<double>(rx_bytes_ - rate_rx0_) / secs);
    rate_tx0_ = tx_bytes_;
    rate_rx0_ = rx_bytes_;
    rate_us_ = now_us;
}

void Conn::log_drops(int64_t now_us) {
    if (now_us - drop_log_us_ < kDropLogUs) return;
    drop_log_us_ = now_us;
    const uint64_t tx = dropped_rate_tx_ - logged_rate_tx_, rx = dropped_rate_rx_ - logged_rate_rx_, st = stale_unrel_ - logged_stale_,
                   oow = out_of_window_ - logged_oow_, bad = malformed_ - logged_malformed_;
    if (!tx && !rx && !st && !oow && !bad) return;
    NXLOG_I(opt_.log_tag,
            "%s: dropped in the last second: %llu unreliable over the send budget (%llu B/s), %llu packets over the receive limit (%u/s), "
            "%llu unreliable older than one delivered, %llu reliable frames outside the window, %llu malformed bodies",
            peer_.c_str(), static_cast<unsigned long long>(tx), static_cast<unsigned long long>(opt_.send_bytes_per_s),
            static_cast<unsigned long long>(rx), opt_.recv_packets_per_s, static_cast<unsigned long long>(st),
            static_cast<unsigned long long>(oow), static_cast<unsigned long long>(bad));
    logged_rate_tx_ = dropped_rate_tx_;
    logged_rate_rx_ = dropped_rate_rx_;
    logged_stale_ = stale_unrel_;
    logged_oow_ = out_of_window_;
    logged_malformed_ = malformed_;
}

void Conn::tick(int64_t now_us, const Sink& send, Fail* fail) {
    roll_rates(now_us);
    log_drops(now_us);
    const double rate = static_cast<double>(opt_.send_bytes_per_s);
    const double burst = std::max(65536.0, rate / 20.0);
    budget_ = std::min(burst, budget_ + rate * static_cast<double>(now_us - budget_us_) / 1e6);
    budget_us_ = now_us;

    if (now_us - last_rx_us_ > int64_t{opt_.timeout_ms} * 1000) {
        *fail = {true, Reason::TimedOut, "nothing from the peer for " + std::to_string((now_us - last_rx_us_) / 1000) + " ms"};
        return;
    }
    if (!flight_.empty()) {
        const int64_t oldest = flight_.begin()->second.first_us;
        if (now_us - oldest > int64_t{opt_.stall_ms} * 1000) {
            *fail = {true, Reason::Stalled, "frame " + std::to_string(flight_.begin()->first) + " unacknowledged for " +
                                               std::to_string((now_us - oldest) / 1000) + " ms after " +
                                               std::to_string(flight_.begin()->second.tries) + " tries (" + std::to_string(pending_bytes()) +
                                               " bytes waiting)"};
            return;
        }
    }
    if (now_us - last_ping_us_ >= int64_t{opt_.keepalive_ms} * 1000) {
        std::vector<uint8_t> p = wire::packet(wire::kPing, token_, 12);
        p.resize(wire::kHeader + 12);
        wire::put32(p.data() + wire::kHeader, ++ping_id_);
        wire::put64(p.data() + wire::kHeader + 4, static_cast<uint64_t>(now_us));
        send_counted(p, now_us, send);
        last_ping_us_ = now_us;
    }
    // resends that are due, oldest first
    for (auto& [seq, f] : flight_) {
        if (f.due_us > now_us) continue;
        const std::vector<uint8_t> p = data_packet(seq, f);
        if (!spend(p.size(), now_us)) break;
        send_counted(p, now_us, send);
        ++f.tries;
        ++resent_;
        f.last_us = now_us;
        f.due_us = now_us + std::min(kMaxRtoUs, rto_us() << std::min<uint32_t>(f.tries - 1, 6));
        ack_due_ = false;
    }
    // new fragments while the window has room: the window is a span of sequence numbers from the oldest unacknowledged frame (the
    // receiver keeps only kWindow frames past the one it waits for), not a count, since frames acknowledged early leave holes in flight_
    auto span = [&] { return flight_.empty() ? 0u : next_seq_ - flight_.begin()->first; };
    while (span() < wire::kWindow && !queue_.empty() && budget_ > 0) {
        Frame f;
        if (!next_fragment(&f)) break;
        const uint32_t seq = next_seq_++;
        const std::vector<uint8_t> p = data_packet(seq, f);
        spend(p.size(), now_us);
        send_counted(p, now_us, send);
        f.first_us = f.last_us = now_us;
        f.tries = 1;
        f.due_us = now_us + rto_us();
        flight_bytes_ += f.tail.size();
        flight_.emplace(seq, std::move(f));
        ack_due_ = false;
    }
    while (!unrel_q_.empty()) {
        std::vector<uint8_t> p = wire::packet(wire::kUnrel, token_, 4 + unrel_q_.front().size());
        p.resize(wire::kHeader + 4);
        wire::put32(p.data() + wire::kHeader, ++unrel_seq_);
        p.insert(p.end(), unrel_q_.front().begin(), unrel_q_.front().end());
        unrel_q_.pop_front();
        if (!spend(p.size(), now_us)) {
            ++dropped_rate_tx_;
            continue;
        }
        send_counted(p, now_us, send);
        ++messages_tx_;
    }
    if (ack_due_) {
        std::vector<uint8_t> p = wire::packet(wire::kAck, token_, wire::kAckBlock);
        put_ack_block(p);
        send_counted(p, now_us, send);   // outside the budget: the peer's window waits on it
        ack_due_ = false;
    }
}

Stats Conn::stats(int64_t now_us) const {
    Stats s;
    s.peer = peer_;
    s.open = true;
    s.rtt_ms = srtt_ms_;
    s.rtt_min_ms = rtt_min_ms_;
    s.rtt_var_ms = rttvar_ms_;
    s.tx_bytes = tx_bytes_;
    s.rx_bytes = rx_bytes_;
    s.tx_packets = tx_packets_;
    s.rx_packets = rx_packets_;
    s.tx_bps = tx_bps_;
    s.rx_bps = rx_bps_;
    s.resent = resent_;
    s.duplicates = duplicates_;
    s.stale_unreliable = stale_unrel_;
    s.dropped_rate_tx = dropped_rate_tx_;
    s.dropped_rate_rx = dropped_rate_rx_;
    s.malformed = malformed_;
    s.messages_tx = messages_tx_;
    s.messages_rx = messages_rx_;
    s.queued_bytes = pending_bytes();
    s.in_flight = flight_.size();
    s.idle_ms = ms(now_us - last_rx_us_);
    return s;
}

}  // namespace nxrt::world_link
