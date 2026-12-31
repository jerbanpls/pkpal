// SPDX-License-Identifier: GPL-3.0-or-later
// Winsock implementation of net/lan_sock.h.
#include "lan_sock.h"
#include "net_policy.h"
#include "relay_server.h"
#include "vnet.h"
#include "win_sock.h"

#include <winsock2.h>
#include <ws2tcpip.h>

#include "nxrt/host_device.h"

#pragma comment(lib, "ws2_32.lib")

namespace nxrt::lan_sock {

namespace {

sockaddr_in any_addr(uint16_t port) {
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(port);
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    return a;
}

}  // namespace

uint32_t route_address(uint32_t to) {
    if (!vnet::ensure_winsock()) return 0;
    const SOCKET s = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == INVALID_SOCKET) return 0;
    sockaddr_in there = any_addr(9), me{};
    there.sin_addr.s_addr = htonl(to);
    int len = sizeof me;
    const bool ok = ::connect(s, reinterpret_cast<const sockaddr*>(&there), sizeof there) == 0 &&   // of a UDP socket: only picks the route
                    ::getsockname(s, reinterpret_cast<sockaddr*>(&me), &len) == 0;
    closesocket(s);
    return ok ? ntohl(me.sin_addr.s_addr) : 0;
}

bool home_address(uint32_t* ip, uint32_t* bcast, std::string* seen) {
    static constexpr const char* kKind[] = {"network card", "a service that joins homes", "virtual adapter", "VPN, tunnel or mobile data"};
    const uint32_t internet = route_address(kInternet);
    unsigned best = ~0u;
    std::string taken;
    for (const vnet::LocalAddr& a : vnet::local_ipv4()) {
        const char* why = nullptr;
        if (!vnet::is_lan_ipv4(a.ip)) why = "not a home network";
        else if (a.mask == 0 || (~a.mask) < 7u) why = "point to point (no room for other devices)";
        vnet::AdapterKind kind = a.kind;
        // a virtual adapter with the way to the internet is the home network behind a bridge or a Hyper-V external switch
        if (kind == vnet::AdapterKind::Virtual && a.ip == internet) kind = vnet::AdapterKind::Home;
        const std::string what = std::string(kKind[static_cast<size_t>(kind)]) + (a.ip == internet ? ", the way to the internet" : "");
        if (!seen->empty()) *seen += ", ";
        *seen += net::format_v4(a.ip) + " on " + a.adapter + " (" + (why ? why : what.c_str()) + ")";
        const unsigned rank = static_cast<unsigned>(kind) * 4 + (vnet::is_link_local(a.ip) ? 2 : 0) + (a.ip == internet ? 0 : 1);
        if (why || rank >= best) continue;
        best = rank;
        *ip = a.ip;
        *bcast = a.ip | ~a.mask;
        taken = "; taken: " + a.adapter + ", " + what;
    }
    *seen += taken;
    return best != ~0u;
}

Handle udp_open(uint16_t port, int recv_timeout_ms, std::string* err) {
    if (!vnet::ensure_winsock()) {
        *err = "Winsock unavailable";
        return kBad;
    }
    SOCKET s = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == INVALID_SOCKET) {
        *err = "no socket";
        return kBad;
    }
    const BOOL on = TRUE;
    ::setsockopt(s, SOL_SOCKET, SO_BROADCAST, reinterpret_cast<const char*>(&on), sizeof on);
    ::setsockopt(s, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&on), sizeof on);   // another program's discovery may share it
    BOOL off = FALSE;   // Windows reports an ICMP port-unreachable from an earlier send as WSAECONNRESET on the next recv: off
    DWORD got = 0;
    WSAIoctl(s, 0x9800000C /* SIO_UDP_CONNRESET */, &off, sizeof off, nullptr, 0, &got, nullptr, nullptr);
    sockaddr_in a = any_addr(port);
    if (::bind(s, reinterpret_cast<const sockaddr*>(&a), sizeof a) != 0) {
        closesocket(s);
        *err = "the UDP port is in use";
        return kBad;
    }
    const DWORD rto = static_cast<DWORD>(recv_timeout_ms);
    ::setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&rto), sizeof rto);
    return static_cast<Handle>(s);
}

bool udp_send(Handle h, uint32_t ip, uint16_t port, const void* p, size_t n) {
    if (h == kBad || !net::dest_allowed(ip)) return false;
    sockaddr_in to{};
    to.sin_family = AF_INET;
    to.sin_port = htons(port);
    to.sin_addr.s_addr = htonl(ip);
    return ::sendto(static_cast<SOCKET>(h), static_cast<const char*>(p), static_cast<int>(n), 0, reinterpret_cast<const sockaddr*>(&to),
                    sizeof to) == static_cast<int>(n);
}

int udp_recv(Handle h, void* p, size_t cap, uint32_t* ip, uint16_t* port) {
    if (h == kBad) return -1;
    sockaddr_in from{};
    int fl = sizeof from;
    const int k = ::recvfrom(static_cast<SOCKET>(h), static_cast<char*>(p), static_cast<int>(cap), 0, reinterpret_cast<sockaddr*>(&from), &fl);
    if (k < 0) {
        switch (WSAGetLastError()) {
            case WSAETIMEDOUT: case WSAEWOULDBLOCK: case WSAECONNRESET: case WSAEINTR: return 0;
            case WSAEMSGSIZE: return static_cast<int>(cap);   // cut to cap
            default: return -1;
        }
    }
    *ip = ntohl(from.sin_addr.s_addr);
    *port = ntohs(from.sin_port);
    return k;
}

void udp_close(Handle h) {
    if (h != kBad) closesocket(static_cast<SOCKET>(h));
}

Handle tcp_listen(uint16_t port, std::string* err) {
    if (!vnet::ensure_winsock()) {
        *err = "Winsock unavailable";
        return kBad;
    }
    SOCKET s = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET) {
        *err = "no socket";
        return kBad;
    }
    if (host_is_linux()) {   // a listener bind fails on TIME_WAIT without it there (a host that restarts within a minute)
        const BOOL on = TRUE;
        ::setsockopt(s, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&on), sizeof on);
    }
    sockaddr_in a = any_addr(port);
    if (::bind(s, reinterpret_cast<const sockaddr*>(&a), sizeof a) != 0 || ::listen(s, 8) != 0) {
        closesocket(s);
        *err = "the TCP port is in use";
        return kBad;
    }
    return static_cast<Handle>(s);
}

tcp::Handle tcp_accept(Handle listener, int timeout_ms, int send_timeout_ms, uint32_t* peer_ip) {
    if (listener == kBad) return tcp::kBad;
    const SOCKET l = static_cast<SOCKET>(listener);
    fd_set r;
    FD_ZERO(&r);
    FD_SET(l, &r);
    timeval tv{timeout_ms / 1000, (timeout_ms % 1000) * 1000};
    if (::select(static_cast<int>(l) + 1, &r, nullptr, nullptr, &tv) <= 0) return tcp::kBad;
    sockaddr_in peer{};
    int len = sizeof peer;
    const SOCKET s = ::accept(l, reinterpret_cast<sockaddr*>(&peer), &len);
    if (s == INVALID_SOCKET) return tcp::kBad;
    if (!net::dest_allowed(ntohl(peer.sin_addr.s_addr))) {   // not this PC, a home network or the tailnet: refused at once
        closesocket(s);
        return tcp::kBad;
    }
    vnet::tune_connection(s, send_timeout_ms);
    *peer_ip = ntohl(peer.sin_addr.s_addr);
    return static_cast<tcp::Handle>(s);
}

void tcp_listen_close(Handle h) {
    if (h != kBad) closesocket(static_cast<SOCKET>(h));
}

}  // namespace nxrt::lan_sock
