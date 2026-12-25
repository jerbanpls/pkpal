// SPDX-License-Identifier: GPL-3.0-or-later
// Winsock implementation of net/tcp.h.
#include "tcp.h"
#include "win_sock.h"

#include <winsock2.h>
#include <ws2tcpip.h>

#include <mutex>

#pragma comment(lib, "ws2_32.lib")

namespace nxrt::tcp {
namespace {

const char* reason(int e) {
    switch (e) {
        case WSAECONNREFUSED: return "connection refused (is the server running on that port?)";
        case WSAETIMEDOUT: return "timed out";
        case WSAENETUNREACH: case WSAEHOSTUNREACH: return "network unreachable";
        default: return nullptr;
    }
}

std::string reason_text(int e) {
    const char* r = reason(e);
    return r ? r : "connection failed (error " + std::to_string(e) + ")";
}

}  // namespace

Handle dial(const std::string& host, uint16_t port, int timeout_ms, int send_timeout_ms, std::string* err) {
    if (!vnet::ensure_winsock()) {
        *err = "Winsock unavailable";
        return kBad;
    }
    addrinfo hints{};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;
    addrinfo* res = nullptr;
    if (getaddrinfo(host.c_str(), std::to_string(port).c_str(), &hints, &res) != 0 || !res) {
        *err = "cannot resolve the host name";
        return kBad;
    }
    SOCKET s = ::socket(res->ai_family, res->ai_socktype, res->ai_protocol);
    if (s == INVALID_SOCKET) {
        freeaddrinfo(res);
        *err = "no socket";
        return kBad;
    }
    const int e = vnet::connect_within(s, res->ai_addr, static_cast<int>(res->ai_addrlen), timeout_ms);
    freeaddrinfo(res);
    if (e != 0) {
        closesocket(s);
        *err = reason_text(e);
        return kBad;
    }
    vnet::tune_connection(s, send_timeout_ms);
    return static_cast<Handle>(s);
}

bool send_all(Handle h, const void* p, size_t n) {
    const char* c = static_cast<const char*>(p);
    while (n) {
        const int k = ::send(static_cast<SOCKET>(h), c, static_cast<int>(n > 0x10000 ? 0x10000 : n), vnet::kSendFlags);
        if (k <= 0) return false;
        c += k;
        n -= static_cast<size_t>(k);
    }
    return true;
}

bool recv_all(Handle h, void* p, size_t n) {
    char* c = static_cast<char*>(p);
    while (n) {
        const int k = ::recv(static_cast<SOCKET>(h), c, static_cast<int>(n > 0x10000 ? 0x10000 : n), 0);
        if (k <= 0) return false;
        c += k;
        n -= static_cast<size_t>(k);
    }
    return true;
}

void shutdown(Handle h) {
    if (h != kBad) ::shutdown(static_cast<SOCKET>(h), SD_BOTH);
}

void close(Handle h) {
    if (h != kBad) closesocket(static_cast<SOCKET>(h));
}

uint32_t peer_ip(Handle h) {
    sockaddr_in a{};
    int len = sizeof a;
    if (h == kBad || getpeername(static_cast<SOCKET>(h), reinterpret_cast<sockaddr*>(&a), &len) != 0 || a.sin_family != AF_INET) return 0;
    return ntohl(a.sin_addr.s_addr);
}

}  // namespace nxrt::tcp
