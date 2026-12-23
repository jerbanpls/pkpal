// SPDX-License-Identifier: GPL-3.0-or-later
// LAN discovery of relays (relay_server.h "LAN discovery"): the request, the relay's reply, and this device's own addresses. Winsock.
#include "relay_server.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <mstcpip.h>
#include <iphlpapi.h>
#include <windows.h>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <set>
#include <utility>

#include "nxrt/entropy.h"
#include "nxrt/text.h"
#include "relay_wire.h"
#include "win_sock.h"

#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "iphlpapi.lib")

#ifndef SIO_UDP_CONNRESET
#define SIO_UDP_CONNRESET _WSAIOW(IOC_VENDOR, 12)   // mstcpip.h, hidden behind some SDK guards
#endif

namespace nxrt::vnet {
namespace {

using Clock = std::chrono::steady_clock;

constexpr char kDiscRequest[8] = {'P', 'K', 'P', 'D', 'I', 'S', 'C', '1'};
constexpr char kDiscReply[8] = {'P', 'K', 'P', 'H', 'O', 'S', 'T', '1'};
constexpr size_t kDiscReplyHdr = 20;   // magic 8 + nonce 8 + u16 port + u8 open rooms + u8 nickname length

}  // namespace

bool is_discovery(const uint8_t* b, size_t n) { return n == kDiscoveryLen && std::memcmp(b, kDiscRequest, sizeof kDiscRequest) == 0; }

std::vector<uint8_t> discovery_reply(const uint8_t* request, uint16_t port, size_t open_rooms, const std::string& nickname) {
    std::vector<uint8_t> rep(kDiscReply, kDiscReply + sizeof kDiscReply);
    rep.insert(rep.end(), request + 8, request + 16);
    wire::put_le(rep, port, 2);
    rep.push_back(static_cast<uint8_t>(std::min<size_t>(open_rooms, 255)));
    const size_t k = text::utf8_cut(nickname, std::min(nickname.size(), kMaxNick));   // <= 32 B: the reply stays shorter than the request
    rep.push_back(static_cast<uint8_t>(k));
    rep.insert(rep.end(), nickname.begin(), nickname.begin() + static_cast<std::ptrdiff_t>(k));
    return rep;
}

std::vector<LocalAddr> local_ipv4() {
    std::vector<LocalAddr> out;
    ULONG len = 16384, r = ERROR_BUFFER_OVERFLOW;
    std::vector<uint8_t> buf;
    for (int i = 0; i < 3 && r == ERROR_BUFFER_OVERFLOW; ++i) {
        buf.assign(len, 0);
        r = GetAdaptersAddresses(AF_INET, GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER, nullptr,
                                 reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buf.data()), &len);
    }
    if (r != NO_ERROR) return out;
    for (auto* a = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buf.data()); a; a = a->Next) {
        if (a->OperStatus != IfOperStatusUp || a->IfType == IF_TYPE_SOFTWARE_LOOPBACK) continue;
        std::string name;
        if (a->FriendlyName) {
            const int k = WideCharToMultiByte(CP_UTF8, 0, a->FriendlyName, -1, nullptr, 0, nullptr, nullptr);
            if (k > 1) {
                name.resize(static_cast<size_t>(k));
                WideCharToMultiByte(CP_UTF8, 0, a->FriendlyName, -1, name.data(), k, nullptr, nullptr);
                name.resize(static_cast<size_t>(k - 1));
            }
        }
        for (auto* u = a->FirstUnicastAddress; u; u = u->Next) {
            const sockaddr* sa = u->Address.lpSockaddr;
            if (!sa || sa->sa_family != AF_INET) continue;
            const uint32_t ip = ntohl(reinterpret_cast<const sockaddr_in*>(sa)->sin_addr.s_addr);
            if (!ip || (ip >> 24) == 127) continue;
            const ULONG pl = u->OnLinkPrefixLength;
            const uint32_t mask = pl == 0 || pl > 32 ? 0 : pl == 32 ? 0xFFFFFFFFu : 0xFFFFFFFFu << (32 - pl);
            out.push_back({ip, mask, name});
        }
    }
    return out;
}

std::vector<FoundRelay> discover_relays(uint16_t port, int wait_ms) {
    std::vector<FoundRelay> out;
    if (!ensure_winsock()) return out;
    const SOCKET s = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == INVALID_SOCKET) return out;
    const BOOL on = TRUE;
    ::setsockopt(s, SOL_SOCKET, SO_BROADCAST, reinterpret_cast<const char*>(&on), sizeof on);
    BOOL off = FALSE;
    DWORD got = 0;
    ::WSAIoctl(s, SIO_UDP_CONNRESET, &off, sizeof off, nullptr, 0, &got, nullptr, nullptr);
    sockaddr_in any{};
    any.sin_family = AF_INET;
    any.sin_addr.s_addr = htonl(INADDR_ANY);
    if (::bind(s, reinterpret_cast<const sockaddr*>(&any), sizeof any) != 0) {
        ::closesocket(s);
        return out;
    }
    uint8_t req[kDiscoveryLen] = {};
    std::memcpy(req, kDiscRequest, sizeof kDiscRequest);
    entropy::fill(req + 8, 8);
    std::set<uint32_t> targets{0xFFFFFFFFu, 0x7F000001u};   // limited broadcast, a relay on this PC
    for (const LocalAddr& a : local_ipv4())
        if (a.mask && a.mask != 0xFFFFFFFFu) targets.insert(a.ip | ~a.mask);   // each interface's directed broadcast
    for (const uint32_t t : targets) {
        sockaddr_in to{};
        to.sin_family = AF_INET;
        to.sin_port = htons(port);
        to.sin_addr.s_addr = htonl(t);
        ::sendto(s, reinterpret_cast<const char*>(req), sizeof req, 0, reinterpret_cast<const sockaddr*>(&to), sizeof to);
    }
    std::set<uint64_t> seen;
    const auto deadline = Clock::now() + std::chrono::milliseconds(wait_ms);
    uint8_t b[kDiscoveryLen + 1];
    for (;;) {
        const auto left = std::chrono::duration_cast<std::chrono::microseconds>(deadline - Clock::now()).count();
        if (left <= 0) break;
        fd_set r;
        FD_ZERO(&r);
        FD_SET(s, &r);
        timeval tv{};
        tv.tv_sec = static_cast<long>(left / 1000000);
        tv.tv_usec = static_cast<decltype(tv.tv_usec)>(left % 1000000);   // long on Linux, int on Darwin
        const int k = ::select(0, &r, nullptr, nullptr, &tv);
        if (k < 0) break;
        if (k == 0) continue;   // the window is over (checked above)
        sockaddr_in from{};
        int fl = sizeof from;
        const int n = ::recvfrom(s, reinterpret_cast<char*>(b), sizeof b, 0, reinterpret_cast<sockaddr*>(&from), &fl);
        if (n < static_cast<int>(kDiscReplyHdr) || n > static_cast<int>(kDiscoveryLen) || from.sin_family != AF_INET) continue;
        if (std::memcmp(b, kDiscReply, sizeof kDiscReply) != 0 || std::memcmp(b + 8, req + 8, 8) != 0) continue;
        const size_t nl = b[19];
        if (kDiscReplyHdr + nl != static_cast<size_t>(n)) continue;
        FoundRelay f;
        f.ip = ntohl(from.sin_addr.s_addr);
        f.port = static_cast<uint16_t>(wire::get_le(b + 16, 2));
        f.open_rooms = b[18];
        f.nickname.assign(reinterpret_cast<const char*>(b + kDiscReplyHdr), nl);
        if (!f.port || !seen.insert((uint64_t{f.ip} << 16) | f.port).second) continue;
        out.push_back(std::move(f));
    }
    ::closesocket(s);
    return out;
}

}  // namespace nxrt::vnet
