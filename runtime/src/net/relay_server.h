// SPDX-License-Identifier: GPL-3.0-or-later
// The relay server inside the runtime ([net] server = auto: the game that hosts runs it), and LAN discovery of relays. Game-independent.
//
//   RelayServer     the relay protocol v4 server (RELAY_PROTOCOL.md: messages, room rules, limits, UDP datagram path; relay_wire.h is the codec).
//                   The launcher's relay (launcher/relay, port 47610) is the same relay as a program, for more connections and rooms.
//                   Threads: accept, UDP, and per client a reader and a writer (bounded queue); one lock over the rooms and clients,
//                   nothing waits on a socket while holding it (UDP sendto aside). Winsock only (runs under Wine/Proton as well).
//   LAN discovery   on the relay's UDP port. Request (64 B): "PKPDISC1" + 8 B nonce + zeros. Reply, only to a request from a private,
//                   link-local or loopback IPv4 address and never longer than the request: "PKPHOST1" + the nonce + u16 TCP port + u8
//                   open rooms (no room code, not full) + u8 nickname length + the host's nickname (<= 32 B). Only a game that hosts on this relay
//                   answers it; the launcher's relay does not. Hosts of every version do, so an old one is found and then answers
//                   ERROR 1 (update needed). The PKP* magics are protocol bytes, the same for every game and fixed
//                   (older builds send and match them).
#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "lobby.h"

namespace nxrt::vnet {

struct RelayServerOptions {
    uint16_t port = kRelayDefaultPort;   // TCP and UDP, on 0.0.0.0
    std::string password;                // empty: none
    std::string nickname = "Relay";      // the discovery reply's host name
    std::string server_version = "nxrt relay";
    bool udp = true;                     // the UDP socket (datagram path and discovery); a failed UDP bind costs only those
    int keepalive_ms = 15000;
};

class RelayServer {
public:
    // Binds and starts. nullptr with a short reason in *why on failure; *in_use: the TCP port is taken (another relay on this PC).
    static std::unique_ptr<RelayServer> start(const RelayServerOptions& opt, std::string* why, bool* in_use);
    ~RelayServer();   // stop()
    // LEFT 3 to every room member, closes every connection, joins every thread.
    void stop();
    uint16_t port() const;
    bool udp() const;   // the UDP socket is open
    struct Impl;

private:
    explicit RelayServer(std::unique_ptr<Impl> im);
    std::unique_ptr<Impl> im_;
};

// ---- LAN discovery ---------------------------------------------------------------------------------------------------------------------
constexpr size_t kDiscoveryLen = 64;
bool is_discovery(const uint8_t* b, size_t n);   // a well-formed request
std::vector<uint8_t> discovery_reply(const uint8_t* request, uint16_t port, size_t open_rooms, const std::string& nickname);

struct FoundRelay {
    uint32_t ip = 0;       // host order, the reply's source address
    uint16_t port = 0;     // the relay's TCP port
    uint8_t open_rooms = 0;
    std::string nickname;
};

// Broadcasts a request to 255.255.255.255:port, every up IPv4 interface's directed broadcast and 127.0.0.1:port, and collects replies
// for wait_ms (the whole window), one entry per address:port.
std::vector<FoundRelay> discover_relays(uint16_t port, int wait_ms);

// What an adapter is, by its name, description and type, the best first for players in one home. The launcher sorts the addresses it
// shows by the same kinds (launcher/app/src/net/addresses.rs).
enum class AdapterKind : uint8_t {
    Home,      // a network card, or nothing known against it
    Overlay,   // a service that joins homes (Tailscale, ZeroTier and such)
    Virtual,   // of virtual machines and containers, Bluetooth
    Tunnel,    // a VPN, a tunnel, mobile data
};

struct LocalAddr {
    uint32_t ip = 0, mask = 0;   // host order
    std::string adapter;         // the friendly name
    AdapterKind kind = AdapterKind::Home;
};
// This PC's IPv4 addresses on adapters that are up, loopback left out.
std::vector<LocalAddr> local_ipv4();

// 10/8, 172.16/12, 192.168/16, 169.254/16, 127/8 (host order).
constexpr bool is_lan_ipv4(uint32_t a) {
    return (a >> 24) == 10 || (a >> 20) == 0xAC1 || (a >> 16) == 0xC0A8 || (a >> 16) == 0xA9FE || (a >> 24) == 127;
}

}  // namespace nxrt::vnet
