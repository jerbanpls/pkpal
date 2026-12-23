// SPDX-License-Identifier: GPL-3.0-or-later
// net/world_link_socket.h on Winsock (the POSIX build: the BSD calls through src/os/compat/winsock2.h).
#include "world_link_socket.h"
#include "win_sock.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <mstcpip.h>

#include <cstdio>
#include <cstdlib>

#ifdef _WIN32
#pragma comment(lib, "ws2_32.lib")
#endif

#ifndef SIO_UDP_CONNRESET
#define SIO_UDP_CONNRESET _WSAIOW(IOC_VENDOR, 12)   // mstcpip.h, hidden behind some SDK guards
#endif

namespace nxrt::world_link {
namespace {
constexpr uintptr_t kBad = ~uintptr_t{0};
constexpr int kBufferBytes = 4 << 20;   // a burst of a large message's fragments, both ways
SOCKET sock(uintptr_t s) { return static_cast<SOCKET>(s); }
}  // namespace

std::string Addr::str() const {
    char b[32];
    std::snprintf(b, sizeof b, "%u.%u.%u.%u:%u", (ip >> 24) & 255, (ip >> 16) & 255, (ip >> 8) & 255, ip & 255, static_cast<unsigned>(port));
    return b;
}

bool resolve(const std::string& address, uint16_t default_port, Addr* out, std::string* err) {
    if (!vnet::ensure_winsock()) { *err = "Winsock unavailable"; return false; }
    std::string host = address;
    uint16_t port = default_port;
    if (!host.empty() && host.front() == '[') { *err = "IPv6 addresses are not supported"; return false; }
    const size_t colon = host.rfind(':');
    if (colon != std::string::npos) {
        const std::string ps = host.substr(colon + 1);
        host.resize(colon);
        char* end = nullptr;
        const unsigned long v = std::strtoul(ps.c_str(), &end, 10);
        if (ps.empty() || !end || *end || v == 0 || v > 65535) { *err = "bad port '" + ps + "'"; return false; }
        port = static_cast<uint16_t>(v);
    }
    if (host.empty()) { *err = "no host"; return false; }
    if (!port) { *err = "no port"; return false; }
    addrinfo hints{};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_DGRAM;
    addrinfo* res = nullptr;
    const int rc = getaddrinfo(host.c_str(), nullptr, &hints, &res);
    if (rc != 0 || !res) {
        *err = "cannot resolve '" + host + "'";
        return false;
    }
    const auto* a = reinterpret_cast<const sockaddr_in*>(res->ai_addr);
    out->ip = ntohl(a->sin_addr.s_addr);
    out->port = port;
    freeaddrinfo(res);
    return true;
}

UdpSocket::~UdpSocket() { close(); }

bool UdpSocket::open(uint16_t port, std::string* err) {
    close();
    if (!vnet::ensure_winsock()) { *err = "Winsock unavailable"; return false; }
    SOCKET s = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == INVALID_SOCKET) { *err = "no UDP socket"; return false; }
    // Windows reports an ICMP port-unreachable from an earlier sendto as WSAECONNRESET on the next recvfrom: switch that off
    BOOL off = FALSE;
    DWORD got = 0;
    WSAIoctl(s, SIO_UDP_CONNRESET, &off, sizeof off, nullptr, 0, &got, nullptr, nullptr);
    unsigned long nb = 1;
    ioctlsocket(s, FIONBIO, &nb);
    const int buf = kBufferBytes;
    setsockopt(s, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char*>(&buf), sizeof buf);
    setsockopt(s, SOL_SOCKET, SO_SNDBUF, reinterpret_cast<const char*>(&buf), sizeof buf);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(port);
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    if (::bind(s, reinterpret_cast<const sockaddr*>(&a), sizeof a) != 0) {
        const int e = WSAGetLastError();
        closesocket(s);
        char b[96];
        std::snprintf(b, sizeof b, "cannot bind UDP port %u (error %d%s)", static_cast<unsigned>(port), e,
                      e == WSAEADDRINUSE ? ": in use" : "");
        *err = b;
        return false;
    }
    sockaddr_in got_a{};
    int len = sizeof got_a;
    getsockname(s, reinterpret_cast<sockaddr*>(&got_a), &len);
    port_ = ntohs(got_a.sin_port);
    s_ = static_cast<uintptr_t>(s);
    return true;
}

void UdpSocket::close() {
    if (s_ != kBad) closesocket(sock(s_));
    s_ = kBad;
}

bool UdpSocket::send_to(const Addr& to, const uint8_t* p, size_t n) {
    if (s_ == kBad) return false;
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(to.port);
    a.sin_addr.s_addr = htonl(to.ip);
    return ::sendto(sock(s_), reinterpret_cast<const char*>(p), static_cast<int>(n), 0, reinterpret_cast<const sockaddr*>(&a), sizeof a) ==
           static_cast<int>(n);
}

int UdpSocket::recv_from(uint8_t* p, size_t cap, Addr* from) {
    if (s_ == kBad) return -1;
    sockaddr_in a{};
    int len = sizeof a;
    const int k = ::recvfrom(sock(s_), reinterpret_cast<char*>(p), static_cast<int>(cap), 0, reinterpret_cast<sockaddr*>(&a), &len);
    if (k >= 0) {
        from->ip = ntohl(a.sin_addr.s_addr);
        from->port = ntohs(a.sin_port);
        return k;
    }
    switch (WSAGetLastError()) {
        case WSAEWOULDBLOCK: case WSAECONNRESET: case WSAEINTR: case WSAETIMEDOUT: return 0;
        case WSAEMSGSIZE:
            from->ip = ntohl(a.sin_addr.s_addr);
            from->port = ntohs(a.sin_port);
            return static_cast<int>(cap) + 1;
        default: return -1;
    }
}

bool UdpSocket::wait(int ms) {
    if (s_ == kBad) return false;
    fd_set rd;
    FD_ZERO(&rd);
    FD_SET(sock(s_), &rd);
    timeval tv{};
    tv.tv_sec = ms / 1000;
    tv.tv_usec = (ms % 1000) * 1000;
    return ::select(static_cast<int>(sock(s_)) + 1, &rd, nullptr, nullptr, &tv) > 0;
}

}  // namespace nxrt::world_link
