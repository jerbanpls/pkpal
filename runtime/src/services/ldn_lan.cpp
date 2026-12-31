// SPDX-License-Identifier: GPL-3.0-or-later
// ldn:u over the home network in the ldn_mitm format ([net] protocol = lan): the same Link Play network a Switch running Atmosphere's
// ldn_mitm, or Ryujinx in its ldn_mitm mode, uses. Discovery is a UDP broadcast on port 11452 (Scan, answered by ScanResponse with the
// host's NetworkInfo); a station joins by TCP to the host's port 11452 (Connect with its NodeInfo) and the host sends SyncNetwork with
// the whole NetworkInfo to every station on each change. Packets: net/lan_proto.h. The game's own traffic then runs on host sockets
// (network_host.cpp, on while its session is started) between the real home-network addresses the node table lists.
// The network id is the one the game passes; its "default" (all ones) becomes the title's own id, as on a console (resolve_default).
// Behaviour follows ldn_mitm and Ryujinx's LdnMitm client (LanDiscovery.cs, MIT) as facts: fake MAC 02:00 + the IPv4 address, channel 6
// when the game gives none, link level 3, network type 2, a random session id and SSID, scan answers waited for up to 1 s (then 33 ms
// for late ones), Connect waits 4 s for the first SyncNetwork, scan results with an empty host name dropped. No code is copied.
// Our own nodes also carry the session variant in reserved bytes (ldn_lan_match.h), so two of ours with different settings refuse.
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <random>
#include <thread>
#include <vector>

#include "nxrt/config.h"
#include "nxrt/log.h"
#include "nxrt/services.h"
#include "../net/lan_proto.h"
#include "../net/lan_sock.h"
#include "../net/net_policy.h"
#include "../net/tcp.h"
#include "ldn_backend.h"
#include "ldn_internal.h"
#include "ldn_lan_match.h"
#include "network_host.h"

namespace nxrt::services::ldn_impl {

namespace {

namespace lan = net::lan;

constexpr int kConnectWaitMs = 4000;   // Connect: the first SyncNetwork must come within this
constexpr int kScanWaitMs = 1000;      // Scan: the first answer
constexpr int kScanLateMs = 33;        // Scan: more answers after the first
constexpr int kSendTimeoutMs = 2000;
constexpr size_t kMaxStations = 32;    // open connections to a host, the seven players and whoever is trying

void fake_mac(uint32_t ip, uint8_t (&mac)[6]) {
    mac[0] = 0x02;
    mac[1] = 0x00;
    mac[2] = static_cast<uint8_t>(ip >> 24);
    mac[3] = static_cast<uint8_t>(ip >> 16);
    mac[4] = static_cast<uint8_t>(ip >> 8);
    mac[5] = static_cast<uint8_t>(ip);
}

void random_bytes(uint8_t* p, size_t n) {
    static std::mutex mu;
    static std::mt19937_64 rng{std::random_device{}()};
    std::lock_guard<std::mutex> lk(mu);
    for (size_t i = 0; i < n; ++i) p[i] = static_cast<uint8_t>(rng());
}

template <class T>
std::vector<uint8_t> pack_of(lan::Type t, const T& v) {
    return lan::pack(t, reinterpret_cast<const uint8_t*>(&v), sizeof v);
}

// One TCP packet: the header, then its body; false when the connection closed or sent something malformed.
bool read_packet(tcp::Handle h, lan::Packet* out) {
    uint8_t buf[lan::kHeaderSize + lan::kBufferSize];
    if (!tcp::recv_all(h, buf, lan::kHeaderSize)) return false;
    const uint16_t len = static_cast<uint16_t>(buf[6] | (buf[7] << 8));
    if (len > lan::kBufferSize) return false;
    if (len && !tcp::recv_all(h, buf + lan::kHeaderSize, len)) return false;
    std::string err;
    if (!lan::parse(buf, lan::kHeaderSize + len, out, &err)) {
        NXLOG_W("net", "ldn lan: a malformed packet (%s): the connection closes", err.c_str());
        return false;
    }
    return true;
}

// What another device says about its network goes to the game and into copies here: the counts stay within their arrays, names end.
void sanitize(NetworkInfo* ni) {
    auto& l = ni->ldn;
    l.advertise_data_size = static_cast<uint16_t>(std::min<size_t>(l.advertise_data_size, sizeof l.advertise_data));
    l.node_count_max = std::min<uint8_t>(l.node_count_max, 8);
    l.node_count = std::min<uint8_t>(l.node_count, 8);
    for (NodeInfo& n : l.nodes) n.user_name[sizeof n.user_name - 1] = 0;
}

// A station on this host: its connection and the thread that reads it.
struct Station {
    tcp::Handle h = tcp::kBad;
    uint32_t ip = 0;
    int node = -1;   // its slot in the node table once its Connect came (-1 before)
    bool ended = false;   // its reader is on its way out: accept_loop clears it away
    std::thread reader;
};

// The process's lan Link Play state (one per process, like the console's ldn service). Threads: the UDP discovery reader (from
// Initialize), the host's accept loop and one reader per station (from CreateNetwork), the station's reader of its host (from Connect).
class LanNet {
public:
    ServiceEvent ev;   // AttachStateChangeEvent

    uint32_t initialize() {
        std::lock_guard<std::mutex> lk(mu_);
        if (state_ != kNone) return 0;
        // Picked at every Initialize from the device's addresses, not the route to the internet: a phone's internet route may be its
        // mobile data (a point to point address), where no console is, and its Wi-Fi may come back later.
        std::string seen;
        if (!lan_sock::home_address(&local_, &bcast_, &seen)) {
            local_ = netsvc::host::local_ip();
            bcast_ = (local_ & 0xFFFFFF00u) | 0xFFu;
            NXLOG_W("net", "ldn lan: no address on a home network (%s): using %s; other devices may not see this one", seen.c_str(),
                    net::format_v4(local_).c_str());
        } else {
            NXLOG_I("net", "ldn lan: home network address %s, broadcast %s (addresses: %s)", net::format_v4(local_).c_str(), net::format_v4(bcast_).c_str(),
                    seen.c_str());
        }
        std::string err;
        udp_ = lan_sock::udp_open(lan::kPort, 200, &err);
        if (udp_ == lan_sock::kBad) NXLOG_W("net", "ldn lan: UDP port %u: %s: scans find nothing and nobody finds this host", lan::kPort, err.c_str());
        udp_run_ = true;
        udp_thread_ = std::thread([this] { udp_loop(); });
        state_ = kInitialized;
        reason_ = kReasonNone;
        NXLOG_I("net", "ldn lan: ready on %s, port %u (ldn_mitm format: Switch consoles with ldn_mitm, Ryujinx in ldn_mitm mode)",
                net::format_v4(local_).c_str(), lan::kPort);
        return 0;
    }

    void finalize() {
        stop_station(kDisconnectedByUser, false);
        stop_host(false);
        {
            std::lock_guard<std::mutex> lk(mu_);
            if (state_ == kNone) return;
            state_ = kNone;
            udp_run_ = false;
        }
        if (udp_thread_.joinable()) udp_thread_.join();
        lan_sock::udp_close(udp_);
        udp_ = lan_sock::kBad;
        ev.signal();
    }

    uint32_t state() {
        std::lock_guard<std::mutex> lk(mu_);
        return state_;
    }
    int16_t reason() {
        std::lock_guard<std::mutex> lk(mu_);
        return reason_;
    }
    uint32_t local_ip() const { return local_; }

    // GetNetworkInfo and friends: only with a network.
    uint32_t network_info(NetworkInfo* out) {
        std::lock_guard<std::mutex> lk(mu_);
        if (state_ != kAccessPointCreated && state_ != kStationConnected) return kInvalidState;
        *out = ni_;
        return 0;
    }

    uint32_t move(State from, State to) {
        {
            std::lock_guard<std::mutex> lk(mu_);
            if (state_ != from) return kInvalidState;
            state_ = to;
        }
        ev.signal();
        return 0;
    }

    uint32_t open_access_point() { return move(kInitialized, kAccessPoint); }
    uint32_t close_access_point() {
        stop_host(true);
        return move(kAccessPoint, kInitialized);
    }
    uint32_t open_station() { return move(kInitialized, kStation); }
    uint32_t close_station() {
        stop_station(kDisconnectedByUser, true);
        return move(kStation, kInitialized);
    }

    uint32_t create_network(const SecurityConfig& sec, const UserConfig& user, const NetworkConfig& cfg) {
        std::lock_guard<std::mutex> lk(mu_);
        if (state_ != kAccessPoint) return kInvalidState;
        std::string err;
        listener_ = lan_sock::tcp_listen(lan::kPort, &err);
        if (listener_ == lan_sock::kBad) {
            NXLOG_W("net", "ldn lan: cannot host: TCP port %u: %s", lan::kPort, err.c_str());
            return kDeviceNotAvailable;
        }
        const std::vector<uint8_t> adv(ni_.ldn.advertise_data, ni_.ldn.advertise_data + ni_.ldn.advertise_data_size);
        ni_ = NetworkInfo{};
        ni_.id.intent = cfg.intent;
        random_bytes(ni_.id.session_id, sizeof ni_.id.session_id);
        fake_mac(local_, ni_.common.bssid);
        ni_.common.ssid.length = 32;
        for (size_t i = 0; i < 32; ++i) {   // printable, like a console's random SSID
            uint8_t b;
            random_bytes(&b, 1);
            ni_.common.ssid.raw[i] = "0123456789abcdef"[b & 15];
        }
        ni_.common.channel = static_cast<int16_t>(cfg.channel ? cfg.channel : 6);
        ni_.common.link_level = 3;
        ni_.common.network_type = 2;
        ni_.ldn.security_mode = sec.mode;
        ni_.ldn.station_accept_policy = accept_policy_;
        ni_.ldn.node_count_max = cfg.node_count_max ? std::min<uint8_t>(cfg.node_count_max, 8) : 8;
        for (int i = 0; i < 8; ++i) ni_.ldn.nodes[i].node_id = static_cast<int8_t>(i);
        self_node(&ni_.ldn.nodes[0], user, cfg.local_comm_version);
        ni_.ldn.nodes[0].node_id = 0;
        ni_.ldn.node_count = 1;
        ni_.ldn.advertise_data_size = static_cast<uint16_t>(std::min<size_t>(adv.size(), sizeof ni_.ldn.advertise_data));
        if (!adv.empty()) std::memcpy(ni_.ldn.advertise_data, adv.data(), ni_.ldn.advertise_data_size);
        host_run_ = true;
        accept_thread_ = std::thread([this] { accept_loop(); });
        state_ = kAccessPointCreated;
        NXLOG_I("net", "ldn lan: hosting network 0x%016llx scene %u for up to %u players on %s", static_cast<unsigned long long>(cfg.intent.local_comm_id),
                cfg.intent.scene_id, ni_.ldn.node_count_max, net::format_v4(local_).c_str());
        ev.signal();
        return 0;
    }

    uint32_t destroy_network() {
        if (state() != kAccessPointCreated) return kInvalidState;
        stop_host(true);
        return 0;
    }

    uint32_t set_advertise(const std::vector<uint8_t>& adv) {
        if (adv.size() > sizeof(NetworkInfo{}.ldn.advertise_data)) return kInvalidArgument;
        std::lock_guard<std::mutex> lk(mu_);
        ni_.ldn.advertise_data_size = static_cast<uint16_t>(adv.size());
        std::memset(ni_.ldn.advertise_data, 0, sizeof ni_.ldn.advertise_data);
        if (!adv.empty()) std::memcpy(ni_.ldn.advertise_data, adv.data(), adv.size());
        if (state_ == kAccessPointCreated) sync_locked();
        return 0;
    }

    uint32_t set_accept_policy(uint8_t p) {
        std::lock_guard<std::mutex> lk(mu_);
        accept_policy_ = p;
        ni_.ldn.station_accept_policy = p;
        return 0;
    }

    uint32_t reject(uint32_t ip) {
        std::shared_ptr<Station> st;
        {
            std::lock_guard<std::mutex> lk(mu_);
            if (state_ != kAccessPointCreated) return kInvalidState;
            for (auto& s : stations_)
                if (s->ip == ip) st = s;
        }
        if (!st) return kNodeNotFound;
        tcp::shutdown(st->h);   // its reader sees the close and frees the node
        return 0;
    }

    uint32_t scan(const ScanFilter& f, std::vector<NetworkInfo>* out, size_t cap) {
        {
            std::lock_guard<std::mutex> lk(mu_);
            if (state_ == kNone) return kInvalidState;
            found_.clear();
        }
        const std::vector<uint8_t> pkt = lan::pack(lan::Type::Scan, nullptr, 0);
        lan_sock::udp_send(udp_, bcast_, lan::kPort, pkt.data(), pkt.size());                           // the home network's broadcast
        lan_sock::udp_send(udp_, 0xFFFFFFFFu, lan::kPort, pkt.data(), pkt.size());                     // and the limited broadcast
        std::unique_lock<std::mutex> lk(mu_);
        if (scan_cv_.wait_for(lk, std::chrono::milliseconds(kScanWaitMs), [this] { return !found_.empty(); })) {
            lk.unlock();
            std::this_thread::sleep_for(std::chrono::milliseconds(kScanLateMs));
            lk.lock();
        }
        std::string seen;
        for (const auto& [ip, ni] : found_) {
            const char* why = out->size() >= cap ? "list full" : mismatch(f, ni);
            if (!why && ni.ldn.nodes[0].user_name[0] == 0) why = "no host name yet";   // a host that has not set itself up yet
            if (!why) out->push_back(ni);
            seen += "; " + describe(ip, ni) + (why ? std::string(" dropped: ") + why : std::string(" listed"));
        }
        char head[128];
        std::snprintf(head, sizeof head, "ldn lan: scan for id 0x%016llx scene %u (filter flags 0x%x): %zu answer(s), %zu listed",
                      static_cast<unsigned long long>(f.id.intent.local_comm_id), f.id.intent.scene_id, f.flag, found_.size(), out->size());
        const std::string line = head + seen;
        if (scan_log_.due(line)) {
            NXLOG_I("net", "%s%s", line.c_str(), scan_log_.skipped ? (" (" + std::to_string(scan_log_.skipped) + " unchanged scans not logged)").c_str() : "");
            scan_log_.skipped = 0;
        }
        return 0;
    }

    uint32_t connect(const NetworkInfo& target, const UserConfig& user, int32_t version) {
        {
            std::lock_guard<std::mutex> lk(mu_);
            if (state_ != kStation) return kInvalidState;
        }
        stop_station(kReasonNone, false);   // what a network that closed by itself left: its thread and its connection
        if (target.ldn.node_count == 0) return kConnectNotFound;
        const uint32_t host_ip = target.ldn.nodes[0].ipv4;
        if (!net::dest_allowed(host_ip)) {
            NXLOG_W("net", "ldn lan: refused to join %s (not your network)", net::format_v4(host_ip).c_str());
            return kConnectNotFound;
        }
        std::string why;
        if (variant_differs(target.ldn.nodes[0], &why)) {
            NXLOG_W("net", "ldn lan: not joining %s: %s", net::format_v4(host_ip).c_str(), why.c_str());
            return kConnectRejected;
        }
        std::string err;
        const tcp::Handle h = tcp::dial(net::format_v4(host_ip), lan::kPort, kConnectWaitMs, kSendTimeoutMs, &err);
        if (h == tcp::kBad) {
            NXLOG_W("net", "ldn lan: cannot reach the host %s:%u: %s", net::format_v4(host_ip).c_str(), lan::kPort, err.c_str());
            return kConnectFailure;
        }
        NodeInfo me{};
        self_node(&me, user, static_cast<int16_t>(version));
        const std::vector<uint8_t> hello = pack_of(lan::Type::Connect, me);
        if (!tcp::send_all(h, hello.data(), hello.size())) {
            tcp::close(h);
            return kConnectFailure;
        }
        std::unique_lock<std::mutex> lk(mu_);
        synced_ = false;
        link_ = h;
        link_run_ = true;
        link_thread_ = std::thread([this, h] { station_loop(h); });
        if (!sync_cv_.wait_for(lk, std::chrono::milliseconds(kConnectWaitMs), [this] { return synced_ || !link_run_; }) || !synced_) {
            lk.unlock();
            stop_station(kReasonNone, false);
            NXLOG_W("net", "ldn lan: the host %s did not answer within %d ms", net::format_v4(host_ip).c_str(), kConnectWaitMs);
            return kConnectTimeout;
        }
        state_ = kStationConnected;
        reason_ = kReasonNone;
        lk.unlock();
        NXLOG_I("net", "ldn lan: joined %s's network (%u players)", net::format_v4(host_ip).c_str(), ni_.ldn.node_count);
        if (const std::string other = variant_unknown(target.ldn.nodes[0]); !other.empty())
            NXLOG_I("net", "ldn lan: %s: %s", net::format_v4(host_ip).c_str(), other.c_str());
        ev.signal();
        return 0;
    }

    uint32_t disconnect() {
        if (state() != kStationConnected) return kInvalidState;
        stop_station(kDisconnectedByUser, true);
        return 0;
    }

    void reset() { finalize(); }

private:
    void self_node(NodeInfo* n, const UserConfig& user, int16_t version) {
        n->ipv4 = local_;
        fake_mac(local_, n->mac);
        n->is_connected = 1;
        std::memcpy(n->user_name, user.user_name, sizeof n->user_name);
        n->user_name[sizeof n->user_name - 1] = 0;
        n->local_comm_version = version;
        mark_node(n);
    }

    // Host: every station that has joined gets the table. Under mu_.
    void sync_locked() {
        const std::vector<uint8_t> pkt = pack_of(lan::Type::SyncNetwork, ni_);
        for (auto& s : stations_)
            if (s->node >= 0) tcp::send_all(s->h, pkt.data(), pkt.size());
    }

    void udp_loop() {
        std::vector<uint8_t> buf(lan::kHeaderSize + lan::kBufferSize);
        while (true) {
            {
                std::lock_guard<std::mutex> lk(mu_);
                if (!udp_run_) return;
            }
            uint32_t ip = 0;
            uint16_t port = 0;
            const int n = lan_sock::udp_recv(udp_, buf.data(), buf.size(), &ip, &port);
            if (n < 0) {
                std::this_thread::sleep_for(std::chrono::milliseconds(200));
                continue;
            }
            if (n == 0 || ip == local_) continue;   // nothing, or our own broadcast
            lan::Packet p;
            std::string err;
            if (!lan::parse(buf.data(), static_cast<size_t>(n), &p, &err)) continue;
            std::lock_guard<std::mutex> lk(mu_);
            if (p.type == lan::Type::Scan && state_ == kAccessPointCreated) {
                const std::vector<uint8_t> ans = pack_of(lan::Type::ScanResponse, ni_);
                lan_sock::udp_send(udp_, ip, port, ans.data(), ans.size());
                const std::string line = "ldn lan: answered a scan from " + net::format_v4(ip) + ":" + std::to_string(port) + " with " + describe(local_, ni_);
                if (answer_log_.due(line)) {
                    NXLOG_I("net", "%s%s", line.c_str(), answer_log_.skipped ? (" (" + std::to_string(answer_log_.skipped) + " repeats not logged)").c_str() : "");
                    answer_log_.skipped = 0;
                }
            } else if (p.type == lan::Type::ScanResponse && p.payload.size() == sizeof(NetworkInfo)) {
                NetworkInfo ni;
                std::memcpy(&ni, p.payload.data(), sizeof ni);
                sanitize(&ni);
                found_[ip] = ni;
                scan_cv_.notify_all();
            }
        }
    }

    void accept_loop() {
        while (true) {
            lan_sock::Handle l;
            {
                std::lock_guard<std::mutex> lk(mu_);
                if (!host_run_) return;
                l = listener_;
            }
            uint32_t peer = 0;
            const tcp::Handle h = lan_sock::tcp_accept(l, 200, kSendTimeoutMs, &peer);
            reap_stations();
            if (h == tcp::kBad) continue;
            auto st = std::make_shared<Station>();
            st->h = h;
            st->ip = peer;
            std::lock_guard<std::mutex> lk(mu_);
            if (!host_run_) {
                tcp::close(h);
                return;
            }
            if (stations_.size() >= kMaxStations) {
                if (refused_++ % 100 == 0) NXLOG_W("net", "ldn lan: %zu connections are open, %s is refused (%llu refused so far)", stations_.size(), net::format_v4(peer).c_str(), static_cast<unsigned long long>(refused_));
                tcp::close(h);
                continue;
            }
            stations_.push_back(st);
            st->reader = std::thread([this, st] { station_reader(st); });
        }
    }

    // Stations whose reader has ended: joined and closed, so that a night of visits and retries does not pile them up.
    void reap_stations() {
        std::vector<std::shared_ptr<Station>> gone;
        {
            std::lock_guard<std::mutex> lk(mu_);
            const auto from = std::stable_partition(stations_.begin(), stations_.end(), [](const auto& s) { return !s->ended; });
            gone.assign(from, stations_.end());
            stations_.erase(from, stations_.end());
        }
        for (auto& s : gone) {
            if (s->reader.joinable()) s->reader.join();
            tcp::close(s->h);
        }
    }

    // Its place in the table is free again. Under mu_.
    void leave_locked(Station& st) {
        if (st.node < 0) return;
        NodeInfo empty{};
        empty.node_id = static_cast<int8_t>(st.node);
        ni_.ldn.nodes[st.node] = empty;
        if (ni_.ldn.node_count) ni_.ldn.node_count--;
        st.node = -1;
        NXLOG_I("net", "ldn lan: %s left (%u players)", net::format_v4(st.ip).c_str(), ni_.ldn.node_count);
    }

    // Host side of one station: its Connect, then nothing but the close (stations send nothing else).
    void station_reader(const std::shared_ptr<Station>& st) {
        lan::Packet p;
        while (read_packet(st->h, &p)) {
            if (p.type != lan::Type::Connect || p.payload.size() != sizeof(NodeInfo)) continue;
            std::lock_guard<std::mutex> lk(mu_);
            if (st->node >= 0) continue;
            for (auto& old : stations_) {   // back after a connection that never closed: the old place goes first, or it counts twice
                if (old == st || old->ip != st->ip || old->node < 0) continue;
                leave_locked(*old);
                tcp::shutdown(old->h);
            }
            int slot = -1;
            for (int i = 1; i < 8 && slot < 0; ++i)
                if (!ni_.ldn.nodes[i].is_connected) slot = i;
            if (slot < 0 || ni_.ldn.node_count >= ni_.ldn.node_count_max || ni_.ldn.station_accept_policy != 0) {
                NXLOG_I("net", "ldn lan: %s may not join (%s)", net::format_v4(st->ip).c_str(), slot < 0 || ni_.ldn.node_count >= ni_.ldn.node_count_max ? "full" : "the game closed the network to new players");
                tcp::shutdown(st->h);
                break;
            }
            NodeInfo n;
            std::memcpy(&n, p.payload.data(), sizeof n);
            std::string why;
            if (variant_differs(n, &why)) {   // a visitor of ours checks this itself; its setting may have changed since its scan
                NXLOG_W("net", "ldn lan: %s may not join: %s", net::format_v4(st->ip).c_str(), why.c_str());
                tcp::shutdown(st->h);
                break;
            }
            n.user_name[sizeof n.user_name - 1] = 0;
            n.ipv4 = st->ip;   // the address it really comes from, and the MAC that goes with it
            fake_mac(st->ip, n.mac);
            n.node_id = static_cast<int8_t>(slot);
            n.is_connected = 1;
            ni_.ldn.nodes[slot] = n;
            ni_.ldn.node_count++;
            st->node = slot;
            NXLOG_I("net", "ldn lan: %s joined as player %d (%u players)", net::format_v4(st->ip).c_str(), slot + 1, ni_.ldn.node_count);
            if (const std::string other = variant_unknown(n); !other.empty())
                NXLOG_I("net", "ldn lan: %s: %s", net::format_v4(st->ip).c_str(), other.c_str());
            sync_locked();
            ev.signal();
        }
        tcp::shutdown(st->h);   // after a malformed packet the other side still thinks it is connected
        std::lock_guard<std::mutex> lk(mu_);
        st->ended = true;
        if (st->node >= 0) {
            leave_locked(*st);
            if (state_ == kAccessPointCreated) sync_locked();
            ev.signal();
        }
    }

    // Station: SyncNetwork from the host until it closes.
    void station_loop(tcp::Handle h) {
        lan::Packet p;
        while (read_packet(h, &p)) {
            if (p.type != lan::Type::SyncNetwork || p.payload.size() != sizeof(NetworkInfo)) continue;
            {
                std::lock_guard<std::mutex> lk(mu_);
                std::memcpy(&ni_, p.payload.data(), sizeof ni_);
                sanitize(&ni_);
                synced_ = true;
            }
            sync_cv_.notify_all();
            ev.signal();
        }
        bool lost = false;
        {
            std::lock_guard<std::mutex> lk(mu_);
            link_run_ = false;
            if (state_ == kStationConnected) {   // the host closed or vanished: the game sees a disconnect
                state_ = kStation;
                reason_ = kDestroyedByUser;
                lost = true;
            }
        }
        sync_cv_.notify_all();
        if (lost) {
            NXLOG_I("net", "ldn lan: the host's network closed");
            ev.signal();
        }
    }

    void stop_station(Reason why, bool signal) {
        tcp::Handle h;
        std::thread t;
        {
            std::lock_guard<std::mutex> lk(mu_);
            h = link_;
            link_ = tcp::kBad;
            t = std::move(link_thread_);
            if (state_ == kStationConnected) {
                state_ = kStation;
                reason_ = why;
            }
        }
        if (h != tcp::kBad) tcp::shutdown(h);
        if (t.joinable()) t.join();
        if (h != tcp::kBad) tcp::close(h);
        if (signal) ev.signal();
    }

    void stop_host(bool signal) {
        std::vector<std::shared_ptr<Station>> sts;
        std::thread acc;
        lan_sock::Handle l;
        {
            std::lock_guard<std::mutex> lk(mu_);
            host_run_ = false;
            sts.swap(stations_);
            acc = std::move(accept_thread_);
            l = listener_;
            listener_ = lan_sock::kBad;
            if (state_ == kAccessPointCreated) {
                state_ = kAccessPoint;
                reason_ = kDestroyedByUser;
            }
        }
        if (acc.joinable()) acc.join();
        lan_sock::tcp_listen_close(l);
        for (auto& s : sts) tcp::shutdown(s->h);
        for (auto& s : sts) {
            if (s->reader.joinable()) s->reader.join();
            tcp::close(s->h);
        }
        if (signal) ev.signal();
    }

    std::mutex mu_;
    std::condition_variable scan_cv_, sync_cv_;
    uint32_t state_ = kNone;
    int16_t reason_ = kReasonNone;
    uint32_t local_ = 0x7F000001u;
    uint32_t bcast_ = 0x7F0000FFu;   // the home network's broadcast address (home_address)
    NetworkInfo ni_{};
    uint8_t accept_policy_ = 0;
    // discovery
    lan_sock::Handle udp_ = lan_sock::kBad;
    bool udp_run_ = false;
    std::thread udp_thread_;
    std::map<uint32_t, NetworkInfo> found_;   // scan answers by sender address
    Quiet scan_log_, answer_log_;
    // host
    lan_sock::Handle listener_ = lan_sock::kBad;
    bool host_run_ = false;
    std::thread accept_thread_;
    std::vector<std::shared_ptr<Station>> stations_;
    uint64_t refused_ = 0;   // connections over kMaxStations; accept thread only
    // station
    tcp::Handle link_ = tcp::kBad;
    bool link_run_ = false;
    bool synced_ = false;
    std::thread link_thread_;
};

LanNet& net_state() {
    static LanNet n;
    return n;
}

// One IUserLocalCommunicationService object on the process's LanNet.
class LanLdn final : public LdnSession, public std::enable_shared_from_this<LanLdn> {
public:
    void add_commands(ipc::Service& s);
    void shutdown() override {
        net_state().finalize();
        forget();
    }

private:
    using H = uint32_t (LanLdn::*)(ipc::Incoming&, ipc::Outgoing&);
    void cmd(ipc::Service& s, uint32_t id, const char* name, H h) {
        std::weak_ptr<LanLdn> w = weak_from_this();
        s.on(id, name, [w, id, name, h](ipc::Incoming& req, ipc::Outgoing& rsp) -> uint32_t {
            note(id, name);
            auto self = w.lock();
            if (!self) return kInvalidState;
            return ((*self).*h)(req, rsp);
        });
    }
    void forget() {
        std::lock_guard<std::mutex> lk(mu_);
        seen_ = {};
        latest_ = {};
    }
    // The game read `ni`: node joins and leaves since the table it read before go into latest_ (GetNetworkInfoLatestUpdate).
    void saw(const NetworkInfo& ni) {
        std::lock_guard<std::mutex> lk(mu_);
        for (size_t i = 0; i < 8; ++i) {
            const uint32_t now = ni.ldn.nodes[i].is_connected ? ni.ldn.nodes[i].ipv4 : 0;
            if (now == seen_[i]) continue;
            if (seen_[i]) latest_[i] |= kNodeDisconnect;
            if (now) latest_[i] |= kNodeConnect;
            seen_[i] = now;
        }
    }
    uint32_t left(uint32_t r) {
        const uint32_t st = net_state().state();
        if (st != kAccessPointCreated && st != kStationConnected) forget();
        return r;
    }

    uint32_t get_state(ipc::Incoming&, ipc::Outgoing& rsp) {
        rsp.put(net_state().state());
        return 0;
    }
    uint32_t get_network_info(ipc::Incoming& req, ipc::Outgoing&) {
        NetworkInfo ni{};
        if (const uint32_t r = net_state().network_info(&ni)) return r;
        buf_write(req.output(0), &ni, sizeof ni);
        saw(ni);
        return 0;
    }
    uint32_t get_ipv4(ipc::Incoming&, ipc::Outgoing& rsp) {
        if (net_state().state() == kNone) return kInvalidState;
        rsp.put(net_state().local_ip());
        rsp.put(kSubnetMask);
        return 0;
    }
    uint32_t get_disconnect_reason(ipc::Incoming&, ipc::Outgoing& rsp) {
        rsp.put(net_state().reason());
        return 0;
    }
    uint32_t get_security_parameter(ipc::Incoming&, ipc::Outgoing& rsp) {
        NetworkInfo ni{};
        if (const uint32_t r = net_state().network_info(&ni)) return r;
        SecurityParameter sp{};
        std::memcpy(sp.data, ni.ldn.security_parameter, sizeof sp.data);
        std::memcpy(sp.session_id, ni.id.session_id, sizeof sp.session_id);
        rsp.put(sp);
        return 0;
    }
    uint32_t get_network_config(ipc::Incoming&, ipc::Outgoing& rsp) {
        NetworkInfo ni{};
        if (const uint32_t r = net_state().network_info(&ni)) return r;
        NetworkConfig c{};
        c.intent = ni.id.intent;
        c.channel = static_cast<uint16_t>(ni.common.channel);
        c.node_count_max = ni.ldn.node_count_max;
        c.local_comm_version = static_cast<uint16_t>(ni.ldn.nodes[0].local_comm_version);
        rsp.put(c);
        return 0;
    }
    uint32_t attach_event(ipc::Incoming&, ipc::Outgoing& rsp) {
        rsp.copied.push_back(net_state().ev.new_handle());
        return 0;
    }
    uint32_t get_latest_update(ipc::Incoming& req, ipc::Outgoing&) {
        NetworkInfo ni{};
        if (const uint32_t r = net_state().network_info(&ni)) return r;
        buf_write(req.output(0), &ni, sizeof ni);
        saw(ni);
        NodeLatestUpdate up[8] = {};
        {
            std::lock_guard<std::mutex> lk(mu_);
            for (size_t i = 0; i < 8; ++i) up[i].state_change = latest_[i];
            latest_ = {};
        }
        buf_write(req.output(1), up, sizeof up);
        return 0;
    }
    uint32_t scan(ipc::Incoming& req, ipc::Outgoing& rsp) {
        ScanFilter f = arg_at<ScanFilter>(req, 8);   // after the s16 channel, 8-aligned
        f.id.intent.local_comm_id = resolve_default(f.id.intent.local_comm_id);
        const ipc::GuestBuffer out = req.output(0);
        const size_t cap = std::min<uint64_t>(out.size / sizeof(NetworkInfo), 64);
        std::vector<NetworkInfo> found;
        if (const uint32_t r = net_state().scan(f, &found, cap)) return r;
        if (!found.empty()) buf_write(out, found.data(), sizeof(NetworkInfo) * found.size());
        rsp.put(static_cast<uint32_t>(found.size()));   // s16 total (the high half is zero)
        return 0;
    }
    uint32_t accept(ipc::Incoming&, ipc::Outgoing&) { return 0; }
    uint32_t open_access_point(ipc::Incoming&, ipc::Outgoing&) { return net_state().open_access_point(); }
    uint32_t close_access_point(ipc::Incoming&, ipc::Outgoing&) { return left(net_state().close_access_point()); }
    uint32_t create_network(ipc::Incoming& req, ipc::Outgoing&) {
        const SecurityConfig sec = arg_at<SecurityConfig>(req, 0);
        const UserConfig user = arg_at<UserConfig>(req, kCreateUser);
        NetworkConfig cfg = arg_at<NetworkConfig>(req, kCreateNetCfg);
        cfg.intent.local_comm_id = resolve_default(cfg.intent.local_comm_id);
        forget();
        return net_state().create_network(sec, user, cfg);
    }
    uint32_t create_network_private(ipc::Incoming&, ipc::Outgoing&) {
        NXLOG_W("net", "ldn lan: CreateNetworkPrivate is not part of the ldn_mitm format: DeviceNotAvailable");
        return kDeviceNotAvailable;
    }
    uint32_t destroy_network(ipc::Incoming&, ipc::Outgoing&) { return left(net_state().destroy_network()); }
    uint32_t reject(ipc::Incoming& req, ipc::Outgoing&) { return net_state().reject(req.read<uint32_t>(0)); }
    uint32_t set_advertise_data(ipc::Incoming& req, ipc::Outgoing&) {
        const ipc::GuestBuffer b = req.input(0);
        std::vector<uint8_t> adv(buf_ptr(b), buf_ptr(b) + (b.addr ? b.size : 0));
        return net_state().set_advertise(adv);
    }
    uint32_t set_accept_policy(ipc::Incoming& req, ipc::Outgoing&) { return net_state().set_accept_policy(req.read<uint8_t>(0)); }
    uint32_t accept_filter(ipc::Incoming&, ipc::Outgoing&) {
        const uint32_t st = net_state().state();
        return st == kAccessPoint || st == kAccessPointCreated ? 0 : kInvalidState;
    }
    uint32_t open_station(ipc::Incoming&, ipc::Outgoing&) { return net_state().open_station(); }
    uint32_t close_station(ipc::Incoming&, ipc::Outgoing&) { return left(net_state().close_station()); }
    uint32_t connect(ipc::Incoming& req, ipc::Outgoing&) {
        NetworkInfo ni{};
        buf_read(req.input(0), &ni, sizeof ni);
        const UserConfig user = arg_at<UserConfig>(req, kConnectUser);
        forget();
        return net_state().connect(ni, user, req.read<int32_t>(kConnectVersion));
    }
    uint32_t connect_private(ipc::Incoming&, ipc::Outgoing&) {
        NXLOG_W("net", "ldn lan: ConnectPrivate is not part of the ldn_mitm format: ConnectNotFound");
        return kConnectNotFound;
    }
    uint32_t disconnect(ipc::Incoming&, ipc::Outgoing&) { return left(net_state().disconnect()); }
    uint32_t initialize(ipc::Incoming&, ipc::Outgoing&) { return net_state().initialize(); }
    uint32_t finalize(ipc::Incoming&, ipc::Outgoing&) {
        if (net_state().state() == kNone) return kInvalidState;
        shutdown();
        return 0;
    }

    std::mutex mu_;
    std::array<uint32_t, 8> seen_{};    // node addresses of the last NetworkInfo the game read (0 = empty slot)
    std::array<uint8_t, 8> latest_{};   // NodeLatestUpdate flags since the last GetNetworkInfoLatestUpdate
};

void LanLdn::add_commands(ipc::Service& s) {
    cmd(s, 0, "GetState", &LanLdn::get_state);
    cmd(s, 1, "GetNetworkInfo", &LanLdn::get_network_info);
    cmd(s, 2, "GetIpv4Address", &LanLdn::get_ipv4);
    cmd(s, 3, "GetDisconnectReason", &LanLdn::get_disconnect_reason);
    cmd(s, 4, "GetSecurityParameter", &LanLdn::get_security_parameter);
    cmd(s, 5, "GetNetworkConfig", &LanLdn::get_network_config);
    cmd(s, 100, "AttachStateChangeEvent", &LanLdn::attach_event);
    cmd(s, 101, "GetNetworkInfoLatestUpdate", &LanLdn::get_latest_update);
    cmd(s, 102, "Scan", &LanLdn::scan);
    cmd(s, 103, "ScanPrivate", &LanLdn::scan);
    cmd(s, 104, "SetWirelessControllerRestriction", &LanLdn::accept);
    cmd(s, 105, "SetWirelessAudioPolicy", &LanLdn::accept);
    cmd(s, 106, "SetProtocol", &LanLdn::accept);
    cmd(s, 200, "OpenAccessPoint", &LanLdn::open_access_point);
    cmd(s, 201, "CloseAccessPoint", &LanLdn::close_access_point);
    cmd(s, 202, "CreateNetwork", &LanLdn::create_network);
    cmd(s, 203, "CreateNetworkPrivate", &LanLdn::create_network_private);
    cmd(s, 204, "DestroyNetwork", &LanLdn::destroy_network);
    cmd(s, 205, "Reject", &LanLdn::reject);
    cmd(s, 206, "SetAdvertiseData", &LanLdn::set_advertise_data);
    cmd(s, 207, "SetStationAcceptPolicy", &LanLdn::set_accept_policy);
    cmd(s, 208, "AddAcceptFilterEntry", &LanLdn::accept_filter);
    cmd(s, 209, "ClearAcceptFilter", &LanLdn::accept_filter);
    cmd(s, 300, "OpenStation", &LanLdn::open_station);
    cmd(s, 301, "CloseStation", &LanLdn::close_station);
    cmd(s, 302, "Connect", &LanLdn::connect);
    cmd(s, 303, "ConnectPrivate", &LanLdn::connect_private);
    cmd(s, 304, "Disconnect", &LanLdn::disconnect);
    cmd(s, 400, "Initialize", &LanLdn::initialize);
    cmd(s, 401, "Finalize", &LanLdn::finalize);
    cmd(s, 402, "InitializeWithVersion", &LanLdn::initialize);
    cmd(s, 403, "SetOperationMode", &LanLdn::accept);
}

class LanBackend final : public LdnBackend {
public:
    const char* name() const override { return "lan"; }
    std::shared_ptr<LdnSession> open(ipc::Service& s) override {
        auto l = std::make_shared<LanLdn>();
        l->add_commands(s);
        return l;
    }
    void reset() override { net_state().reset(); }
};

}  // namespace

LdnBackend& lan_backend() {
    static LanBackend b;
    return b;
}

}  // namespace nxrt::services::ldn_impl
