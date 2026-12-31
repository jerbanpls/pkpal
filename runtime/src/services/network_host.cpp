// SPDX-License-Identifier: GPL-3.0-or-later
// Host sockets: the table of real host TCP/UDP sockets behind bsd and ssl, for Cloud Islands and lan Link Play. See network_host.h.
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include "../net/net_policy.h"
#include "network_cloud.h"
#include "network_host.h"
#include "ldn_backend.h"
#include "ldn_protocol.h"

#include <winsock2.h>
#include <ws2tcpip.h>

#include <atomic>
#include <chrono>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <vector>

#include "nxrt/log.h"
#include "nxrt/write_watch.h"
#include "../net/lan_sock.h"
#include "../net/win_sock.h"
#if !defined(_WIN32)
#include <cerrno>
#endif

#pragma comment(lib, "ws2_32.lib")

namespace nxrt::services::netsvc::host {

namespace {

struct Sock {
    SOCKET s = INVALID_SOCKET;        // the socket (an event descriptor: the read end of its loopback pair)
    SOCKET wake = INVALID_SOCKET;     // event descriptor only: the write end; one byte sits in the pair while the counter is not 0
    bool nonblock = false;
    bool event = false;
    bool semaphore = false;
    uint64_t counter = 0;
    std::mutex mu;                    // the counter and the wake byte
    int type = vsock::kSockStream;
    uint32_t as_local = 0;            // a datagram socket the game bound to this PC's address: bound to any address, named as asked (0: not)
    std::map<uint64_t, int32_t> opts;   // (level << 32 | option) -> the last int set: read back by getsockopt (gRPC verifies what it set)
    ~Sock() {
        if (s != INVALID_SOCKET) closesocket(s);
        if (wake != INVALID_SOCKET) closesocket(wake);
    }
};

// A connected loopback TCP pair (Winsock has no socketpair).
bool loop_pair(SOCKET* rd, SOCKET* wr) {
    const SOCKET l = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (l == INVALID_SOCKET) return false;
    sockaddr_in sa{};
    sa.sin_family = AF_INET;
    sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    int len = sizeof sa;
    bool ok = ::bind(l, reinterpret_cast<sockaddr*>(&sa), sizeof sa) == 0 && ::listen(l, 1) == 0 &&
              ::getsockname(l, reinterpret_cast<sockaddr*>(&sa), &len) == 0;
    SOCKET c = INVALID_SOCKET, a = INVALID_SOCKET;
    if (ok) {
        c = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        ok = c != INVALID_SOCKET && ::connect(c, reinterpret_cast<sockaddr*>(&sa), sizeof sa) == 0;
    }
    if (ok) {
        a = ::accept(l, nullptr, nullptr);
        ok = a != INVALID_SOCKET;
    }
    closesocket(l);
    if (!ok) {
        if (c != INVALID_SOCKET) closesocket(c);
        return false;
    }
    *rd = a;
    *wr = c;
    return true;
}

struct Table {
    std::mutex mu;
    std::map<int, std::shared_ptr<Sock>> socks;
    int next = kFdBase;
};

Table& tbl() {
    static Table t;
    return t;
}

std::shared_ptr<Sock> get(int fd) {
    Table& t = tbl();
    std::lock_guard<std::mutex> lk(t.mu);
    auto it = t.socks.find(fd);
    return it == t.socks.end() ? nullptr : it->second;
}

// Winsock error -> Linux errno number (what bsd answers).
uint32_t lin(int wsa) {
    switch (wsa) {
        case 0: return 0;
        case WSAEWOULDBLOCK: return vsock::kEagain;
        case WSAEINPROGRESS: case WSAEALREADY: return 114;   // EALREADY
        case WSAECONNREFUSED: return 111;                     // ECONNREFUSED
        case WSAETIMEDOUT: return 110;                        // ETIMEDOUT
        case WSAECONNRESET: return 104;                       // ECONNRESET
        case WSAECONNABORTED: return 103;                     // ECONNABORTED
        case WSAEISCONN: return 106;                          // EISCONN
        case WSAENOTCONN: return vsock::kEnotconn;
        case WSAEADDRINUSE: return vsock::kEaddrinuse;
        case WSAEADDRNOTAVAIL: return vsock::kEaddrnotavail;
        case WSAENETUNREACH: return vsock::kEnetunreach;
        case WSAEHOSTUNREACH: return 113;                     // EHOSTUNREACH
        case WSAENETDOWN: return vsock::kEnetdown;
        case WSAEMSGSIZE: return vsock::kEmsgsize;
        case WSAEINVAL: return vsock::kEinval;
        case WSAEBADF:
#if WSAENOTSOCK != WSAEBADF   // the POSIX <winsock2.h> makes both EBADF
        case WSAENOTSOCK:
#endif
            return vsock::kEbadf;
        case WSAEMFILE: return vsock::kEmfile;
        case WSAEACCES: return vsock::kEacces;
        case WSAEOPNOTSUPP: return vsock::kEopnotsupp;
        case WSAEAFNOSUPPORT: return vsock::kEafnosupport;
        case WSAEPROTONOSUPPORT: return vsock::kEprotonosupport;
        case WSAESHUTDOWN: return vsock::kEpipe;
        default: return vsock::kEinval;
    }
}

vsock::Ret fail(uint32_t e) { return {-1, e}; }
vsock::Ret wsafail() { return fail(lin(WSAGetLastError())); }

sockaddr_in to_sa(vsock::Addr a) {
    sockaddr_in sa{};
    sa.sin_family = AF_INET;
    sa.sin_port = htons(a.port);
    sa.sin_addr.s_addr = htonl(a.ip);
    return sa;
}

vsock::Addr from_sa(const sockaddr_in& sa) { return {ntohl(sa.sin_addr.s_addr), ntohs(sa.sin_port)}; }

// FreeBSD poll bits (the Switch's) <-> Winsock's.
constexpr int16_t kPollIn = 1, kPollPri = 2, kPollOut = 4, kPollErr = 8, kPollHup = 0x10, kPollNval = 0x20;

SHORT to_wsa_events(int16_t e) {
    SHORT w = 0;
    if (e & (kPollIn | kPollPri)) w |= POLLRDNORM;
    if (e & kPollOut) w |= POLLWRNORM;
    return w;
}

int16_t from_wsa_events(SHORT w) {
    int16_t e = 0;
    if (w & (POLLRDNORM | POLLRDBAND)) e |= kPollIn;
    if (w & POLLPRI) e |= kPollPri;
    if (w & POLLWRNORM) e |= kPollOut;
    if (w & POLLERR) e |= kPollErr;
    if (w & POLLHUP) e |= kPollHup;
    if (w & POLLNVAL) e |= kPollNval;
    return e;
}

using vnet::kSendFlags;
using vnet::no_sigpipe;
using vnet::set_nonblock;

// Where a host socket may connect or send. lan Link Play stays on the home network (net_policy.h); Cloud Islands reaches the server
// the player set in [net] cloud_server and the peers it names, wherever they are.
bool dest_ok(uint32_t ip) { return cloud::enabled() || net::dest_allowed(ip); }

vsock::Ret add_fd(const std::shared_ptr<Sock>& sk);

}  // namespace

bool on() {
    static const bool islands = [] {
        if (cloud::enabled()) NXLOG_I("net", "host sockets on (Cloud Islands)");
        return cloud::enabled();
    }();
    return islands || ldn_impl::session_started(ldn_impl::Protocol::Lan);
}

bool is_host_fd(int fd) { return fd >= kFdBase && get(fd) != nullptr; }

bool any_host_fd(const PollFd* fds, size_t n) {
    for (size_t i = 0; i < n; ++i)
        if (fds[i].fd >= kFdBase && is_host_fd(fds[i].fd)) return true;
    return false;
}

vsock::Ret socket(int domain, int type, int protocol) {
    (void)protocol;
    if (!on() || !vnet::ensure_winsock()) return fail(vsock::kEnetdown);
    if (domain != vsock::kAfInet) return fail(vsock::kEafnosupport);
    const int base = type & 0xFFFF;
    if (base != vsock::kSockStream && base != vsock::kSockDgram) return fail(vsock::kEprotonosupport);
    const bool dgram = base == vsock::kSockDgram;
    const SOCKET s = dgram ? ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP) : ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET) return wsafail();
    no_sigpipe(s);
    if (dgram) {   // Winsock reports an ICMP port-unreachable as WSAECONNRESET on the next receive: off, as on every other system
        DWORD off = 0, got = 0;
        WSAIoctl(s, 0x9800000C /* SIO_UDP_CONNRESET */, &off, sizeof off, nullptr, 0, &got, nullptr, nullptr);
    }
    auto sk = std::make_shared<Sock>();
    sk->s = s;
    sk->type = base;
    if (type & vsock::kSockNonblock) {
        set_nonblock(s, true);
        sk->nonblock = true;
    }
    const vsock::Ret r = add_fd(sk);
    if (!r.err) NXLOG_D("net", "host: %s socket fd %d%s", dgram ? "UDP" : "TCP", r.ret, sk->nonblock ? " (non-blocking)" : "");
    return r;
}

uint32_t local_ip() {
    using Clock = std::chrono::steady_clock;
    static std::mutex mu;
    static uint32_t ip = 0;
    static Clock::time_point at;
    std::lock_guard<std::mutex> lk(mu);
    const Clock::time_point now = Clock::now();
    if (ip && now - at < std::chrono::seconds(1)) return ip;   // looked up again soon: Wi-Fi changes, a VPN starts, the device sleeps
    at = now;
    // With Cloud Islands the address on the way to the server: the other players are there, and a VPN may hold the way to the internet.
    // A server on this device says nothing about the network.
    const uint32_t server = cloud::enabled() ? cloud::server_ip() : 0;
    uint32_t found = server && (server >> 24) != 127 ? lan_sock::route_address(server) : 0;
    const bool by_server = found != 0;
    if (!found) found = lan_sock::route_address(lan_sock::kInternet);
    if (!found) found = 0x7F000001u;
    if (found != ip)
        NXLOG_I("net", "host: this device's address for peers is %s (%s)%s", net::format_v4(found).c_str(),
                by_server ? "the way to the Cloud Islands server" : found == 0x7F000001u ? "no network" : "the way to the internet",
                ip ? (", was " + net::format_v4(ip)).c_str() : "");
    ip = found;
    return ip;
}

bool is_dgram(int fd) {
    auto sk = get(fd);
    return sk && !sk->event && sk->type == vsock::kSockDgram;
}

vsock::Ret sendto(int fd, const void* p, size_t n, int flags, const vsock::Addr* to) {
    auto sk = get(fd);
    if (!sk || sk->event) return fail(vsock::kEbadf);
    if (to && !dest_ok(to->ip)) {
        static std::atomic<unsigned> refused{0};   // the game may send every frame: the first, then every 256th
        const unsigned k = refused++;
        if (k % 256 == 0) NXLOG_W("net", "host: refused a send to %s:%u (not your network; %u refused before)", net::format_v4(to->ip).c_str(), to->port, k);
        return fail(vsock::kEnetunreach);
    }
    const bool dontwait = (flags & vsock::kMsgDontwait) && !sk->nonblock;
    if (dontwait) set_nonblock(sk->s, true);
    const mem::ww::OsReadScope rs(p, n);   // the call fails on a page that is not accessible
    int r;
    if (to) {
        sockaddr_in sa = to_sa(*to);
        r = ::sendto(sk->s, static_cast<const char*>(p), static_cast<int>(n), kSendFlags, reinterpret_cast<sockaddr*>(&sa), sizeof sa);
    } else {
        r = ::send(sk->s, static_cast<const char*>(p), static_cast<int>(n), kSendFlags);
    }
    const int e = r < 0 ? WSAGetLastError() : 0;
    if (dontwait) set_nonblock(sk->s, false);
    if (r < 0) return fail(lin(e));
    return {r, 0};
}

vsock::Ret recvfrom(int fd, void* p, size_t n, int flags, vsock::Addr* from) {
    auto sk = get(fd);
    if (!sk || sk->event) return fail(vsock::kEbadf);
    const bool dontwait = (flags & vsock::kMsgDontwait) && !sk->nonblock;
    if (dontwait) set_nonblock(sk->s, true);
    sockaddr_in sa{};
    int sl = sizeof sa;
    const mem::ww::OsWriteScope ws(p, n);   // the call fails on a page that is read-only, and a datagram is then lost
    int r = ::recvfrom(sk->s, static_cast<char*>(p), static_cast<int>(n > 0x7fffffff ? 0x7fffffff : n), (flags & vsock::kMsgPeek) ? MSG_PEEK : 0,
                       reinterpret_cast<sockaddr*>(&sa), &sl);
    int e = r < 0 ? WSAGetLastError() : 0;
    if (r < 0 && e == WSAEMSGSIZE) {   // a datagram longer than the buffer: the buffer is full, the rest is dropped
        r = static_cast<int>(n);
        e = 0;
    }
    if (dontwait) set_nonblock(sk->s, false);
    if (r < 0) return fail(lin(e));
    if (from) *from = from_sa(sa);
    return {r, 0};
}

namespace {
vsock::Ret add_fd(const std::shared_ptr<Sock>& sk) {
    Table& t = tbl();
    std::lock_guard<std::mutex> lk(t.mu);
    if (t.socks.size() >= 200) return fail(vsock::kEmfile);
    int fd = t.next;
    while (t.socks.count(fd)) fd = fd + 1 >= kFdBase + 0x100 ? kFdBase : fd + 1;
    t.next = fd + 1 >= kFdBase + 0x100 ? kFdBase : fd + 1;
    t.socks[fd] = sk;
    return {fd, 0};
}
}  // namespace

vsock::Ret eventfd(uint64_t init, int flags) {
    if (!on() || !vnet::ensure_winsock()) return fail(vsock::kEnetdown);
    auto sk = std::make_shared<Sock>();
    if (!loop_pair(&sk->s, &sk->wake)) return wsafail();
    sk->event = true;
    sk->semaphore = (flags & 1) != 0;
    sk->nonblock = (flags & 4) != 0 || (flags & vsock::kONonblock) != 0;
    sk->counter = init;
    if (init) ::send(sk->wake, "x", 1, 0);
    const vsock::Ret r = add_fd(sk);
    if (!r.err) NXLOG_D("net", "host: event descriptor fd %d (initial %llu, flags 0x%x)", r.ret, static_cast<unsigned long long>(init), flags);
    return r;
}

constexpr int kReconnectMs = 5000;   // the game's own thread waits for it

// Swap the socket under fd for a new TCP connection to `to` (before any data was sent on the old one). false: nothing changed.
bool reconnect(int fd, vsock::Addr to) {
    auto sk = get(fd);
    if (!sk || sk->event || !dest_ok(to.ip)) return false;
    const SOCKET n = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (n == INVALID_SOCKET) return false;
    sockaddr_in sa = to_sa(to);
    if (const int e = vnet::connect_within(n, reinterpret_cast<sockaddr*>(&sa), sizeof sa, kReconnectMs); e != 0) {
        NXLOG_W("net", "host: nothing answers on %u.%u.%u.%u:%u (Winsock %d): the connection stays as it is", to.ip >> 24,
                (to.ip >> 16) & 255, (to.ip >> 8) & 255, to.ip & 255, to.port, e);
        closesocket(n);
        return false;
    }
    const BOOL on = TRUE;
    ::setsockopt(n, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&on), sizeof on);
    no_sigpipe(n);
    if (sk->nonblock) set_nonblock(n, true);
    const SOCKET old = sk->s;
    sk->s = n;
    closesocket(old);
    return true;
}

int dup(int fd) {
    auto sk = get(fd);
    if (!sk) return -1;
    const vsock::Ret r = add_fd(sk);
    return r.err ? -1 : r.ret;
}

vsock::Ret connect(int fd, vsock::Addr a) {
    auto sk = get(fd);
    if (!sk) return fail(vsock::kEbadf);
    NXLOG_D("net", "host: connect fd %d -> %u.%u.%u.%u:%u", fd, a.ip >> 24, (a.ip >> 16) & 255, (a.ip >> 8) & 255, a.ip & 255, a.port);
    if (!dest_ok(a.ip)) {
        NXLOG_W("net", "host: refused a connection to %s:%u (not your network)", net::format_v4(a.ip).c_str(), a.port);
        return fail(vsock::kEnetunreach);
    }
    sockaddr_in sa = to_sa(a);
    if (::connect(sk->s, reinterpret_cast<sockaddr*>(&sa), sizeof sa) == 0) return {0, 0};
    const int e = WSAGetLastError();
    if (e == WSAEWOULDBLOCK) return fail(115);   // EINPROGRESS: the game polls for writability, then reads SO_ERROR
#if !defined(_WIN32)
    if (e == EINPROGRESS) return fail(115);      // the same, as a BSD stack says it
#endif
    NXLOG_W("net", "host: connect fd %d failed (Winsock %d)", fd, e);
    return fail(lin(e));
}

vsock::Ret bind(int fd, vsock::Addr a) {
    auto sk = get(fd);
    if (!sk) return fail(vsock::kEbadf);
    NXLOG_D("net", "host: bind fd %d to %u.%u.%u.%u:%u", fd, a.ip >> 24, (a.ip >> 16) & 255, (a.ip >> 8) & 255, a.ip & 255, a.port);
    if (sk->type == vsock::kSockDgram && a.ip == local_ip() && a.ip != 0x7F000001u) {
        // Winsock cannot send from a socket bound to the LAN address to 127.0.0.1 (a STUN server on this PC): bind to any address.
        sk->as_local = a.ip;
        a.ip = 0;
    }
    sockaddr_in sa = to_sa(a);
    if (::bind(sk->s, reinterpret_cast<sockaddr*>(&sa), sizeof sa) != 0) return wsafail();
    return {0, 0};
}

vsock::Ret send(int fd, const void* p, size_t n, int flags) {
    auto sk = get(fd);
    if (!sk) return fail(vsock::kEbadf);
    if (sk->event) {
        if (n < 8) return fail(vsock::kEinval);
        uint64_t add = 0;
        std::memcpy(&add, p, 8);
        std::lock_guard<std::mutex> lk(sk->mu);
        if (sk->counter == 0 && add) ::send(sk->wake, "x", 1, 0);
        sk->counter += add;
        return {8, 0};
    }
    const bool dontwait = (flags & vsock::kMsgDontwait) && !sk->nonblock;
    if (dontwait) set_nonblock(sk->s, true);
    const mem::ww::OsReadScope rs(p, n);   // as in sendto
    const int r = ::send(sk->s, static_cast<const char*>(p), static_cast<int>(n > 0x7fffffff ? 0x7fffffff : n), kSendFlags);
    const int e = r < 0 ? WSAGetLastError() : 0;
    if (dontwait) set_nonblock(sk->s, false);
    if (r < 0) return fail(lin(e));
    return {r, 0};
}

vsock::Ret recv(int fd, void* p, size_t n, int flags) {
    auto sk = get(fd);
    if (!sk) return fail(vsock::kEbadf);
    if (sk->event) {
        if (n < 8) return fail(vsock::kEinval);
        for (;;) {
            {
                std::lock_guard<std::mutex> lk(sk->mu);
                if (sk->counter) {
                    const uint64_t v = sk->semaphore ? 1 : sk->counter;
                    sk->counter -= v;
                    if (sk->counter == 0) {
                        char c;
                        ::recv(sk->s, &c, 1, 0);
                    }
                    std::memcpy(p, &v, 8);
                    return {8, 0};
                }
            }
            if (sk->nonblock || (flags & vsock::kMsgDontwait)) return fail(vsock::kEagain);
            WSAPOLLFD pf{};
            pf.fd = sk->s;
            pf.events = POLLRDNORM;
            if (WSAPoll(&pf, 1, 1000) == SOCKET_ERROR) return wsafail();
        }
    }
    const bool dontwait = (flags & vsock::kMsgDontwait) && !sk->nonblock;
    if (dontwait) set_nonblock(sk->s, true);
    const mem::ww::OsWriteScope ws(p, n);   // as in recvfrom
    const int r = ::recv(sk->s, static_cast<char*>(p), static_cast<int>(n > 0x7fffffff ? 0x7fffffff : n), (flags & vsock::kMsgPeek) ? MSG_PEEK : 0);
    const int e = r < 0 ? WSAGetLastError() : 0;
    if (dontwait) set_nonblock(sk->s, false);
    if (r < 0) return fail(lin(e));
    return {r, 0};
}

vsock::Ret shutdown(int fd, int how) {
    auto sk = get(fd);
    if (!sk) return fail(vsock::kEbadf);
    const int h = how == vsock::kShutRd ? SD_RECEIVE : how == vsock::kShutWr ? SD_SEND : SD_BOTH;
    if (::shutdown(sk->s, h) != 0) return wsafail();
    return {0, 0};
}

vsock::Ret close(int fd) {
    Table& t = tbl();
    std::shared_ptr<Sock> sk;
    {
        std::lock_guard<std::mutex> lk(t.mu);
        auto it = t.socks.find(fd);
        if (it == t.socks.end()) return fail(vsock::kEbadf);
        sk = it->second;
        t.socks.erase(it);
    }
    NXLOG_D("net", "host: close fd %d", fd);   // the socket closes with its last descriptor (ssl keeps its own)
    return {0, 0};
}

vsock::Ret fcntl(int fd, int cmd, int arg) {
    auto sk = get(fd);
    if (!sk) return fail(vsock::kEbadf);
    NXLOG_D("net", "host: fcntl fd %d cmd %d arg 0x%x", fd, cmd, arg);
    if (cmd == vsock::kFGetFl) return {sk->nonblock ? (vsock::kONonblock | 4) : 0, 0};   // Linux's and FreeBSD's O_NONBLOCK bits
    if (cmd == vsock::kFSetFl) {
        const bool nb = (arg & vsock::kONonblock) || (arg & 4);
        if (!sk->event) set_nonblock(sk->s, nb);
        sk->nonblock = nb;
        return {0, 0};
    }
    return fail(vsock::kEinval);
}

vsock::Ret setsockopt(int fd, int level, int opt, const void* v, size_t n) {
    auto sk = get(fd);
    if (!sk) return fail(vsock::kEbadf);
    const uint8_t* b = static_cast<const uint8_t*>(v);
    {
        int32_t first = 0;
        if (n >= 4) std::memcpy(&first, b, 4);
        NXLOG_D("net", "host: setsockopt fd %d level 0x%x opt 0x%x len %zu value 0x%x", fd, level, opt, n, first);
        std::lock_guard<std::mutex> lk(sk->mu);
        sk->opts[(static_cast<uint64_t>(static_cast<uint32_t>(level)) << 32) | static_cast<uint32_t>(opt)] = first;
    }
    if (level == vsock::kSolSocket) {
        switch (opt) {
            case vsock::kSoSndTimeo:
            case vsock::kSoRcvTimeo: {
                // FreeBSD timeval {i64 sec, i64 usec}; Winsock wants milliseconds
                int64_t sec = 0, usec = 0;
                if (n >= 16) {
                    std::memcpy(&sec, b, 8);
                    std::memcpy(&usec, b + 8, 8);
                } else if (n >= 8) {
                    int32_t s32 = 0, u32v = 0;
                    std::memcpy(&s32, b, 4);
                    std::memcpy(&u32v, b + 4, 4);
                    sec = s32;
                    usec = u32v;
                }
                const DWORD ms = static_cast<DWORD>(sec * 1000 + usec / 1000);
                ::setsockopt(sk->s, SOL_SOCKET, opt == vsock::kSoSndTimeo ? SO_SNDTIMEO : SO_RCVTIMEO, reinterpret_cast<const char*>(&ms), sizeof ms);
                return {0, 0};
            }
            case 0x80: {   // SO_LINGER {i32 onoff, i32 linger}
                linger lg{};
                if (n >= 8) {
                    int32_t on = 0, t = 0;
                    std::memcpy(&on, b, 4);
                    std::memcpy(&t, b + 4, 4);
                    lg.l_onoff = static_cast<u_short>(on != 0);
                    lg.l_linger = static_cast<u_short>(t);
                }
                ::setsockopt(sk->s, SOL_SOCKET, SO_LINGER, reinterpret_cast<const char*>(&lg), sizeof lg);
                return {0, 0};
            }
            case vsock::kSoReuseAddr:
            case vsock::kSoSndBuf:
            case vsock::kSoRcvBuf:
            case vsock::kSoBroadcast:
            case 8: {   // SO_KEEPALIVE; FreeBSD's option numbers are Winsock's (and macOS's) but not Linux's: pass the host's own
                int val = 0;
                if (n >= 4) std::memcpy(&val, b, 4);
                const int host = opt == vsock::kSoReuseAddr ? SO_REUSEADDR
                               : opt == vsock::kSoSndBuf    ? SO_SNDBUF
                               : opt == vsock::kSoRcvBuf    ? SO_RCVBUF
                               : opt == vsock::kSoBroadcast ? SO_BROADCAST
                                                            : SO_KEEPALIVE;
                ::setsockopt(sk->s, SOL_SOCKET, host, reinterpret_cast<const char*>(&val), sizeof val);
                return {0, 0};
            }
            default:
                return {0, 0};   // SO_NOSIGPIPE and the rest: accepted
        }
    }
    if (level == 6 && opt == 1) {   // IPPROTO_TCP TCP_NODELAY
        int val = 0;
        if (n >= 4) std::memcpy(&val, b, 4);
        const BOOL on = val != 0;
        ::setsockopt(sk->s, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&on), sizeof on);
        return {0, 0};
    }
    return {0, 0};   // IP_TOS, TCP keepalive tuning and the like: accepted
}

vsock::Ret getsockopt(int fd, int level, int opt, void* v, size_t* n) {
    auto sk = get(fd);
    if (!sk) return fail(vsock::kEbadf);
    NXLOG_D("net", "host: getsockopt fd %d level 0x%x opt 0x%x len %zu", fd, level, opt, *n);
    int32_t val = 0;
    if (level == vsock::kSolSocket && opt == vsock::kSoError) {
        int so = 0, len = sizeof so;
        if (::getsockopt(sk->s, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&so), &len) != 0) return wsafail();
        val = static_cast<int32_t>(lin(so));
    } else if (level == vsock::kSolSocket && opt == vsock::kSoType) {
        val = sk->type;
    } else {
        std::lock_guard<std::mutex> lk(sk->mu);
        auto it = sk->opts.find((static_cast<uint64_t>(static_cast<uint32_t>(level)) << 32) | static_cast<uint32_t>(opt));
        if (it != sk->opts.end()) val = it->second;
    }
    if (*n >= 4) std::memcpy(v, &val, 4);
    *n = *n >= 4 ? 4 : 0;
    return {0, 0};
}

vsock::Ret getsockname(int fd, vsock::Addr* a) {
    auto sk = get(fd);
    if (!sk) return fail(vsock::kEbadf);
    sockaddr_in sa{};
    int len = sizeof sa;
    if (::getsockname(sk->s, reinterpret_cast<sockaddr*>(&sa), &len) != 0) return wsafail();
    *a = from_sa(sa);
    if (sk->as_local && a->ip == 0) a->ip = sk->as_local;
    if (sk->type == vsock::kSockDgram)
        NXLOG_D("net", "host: udp fd %d is %u.%u.%u.%u:%u", fd, a->ip >> 24, (a->ip >> 16) & 255, (a->ip >> 8) & 255, a->ip & 255, a->port);
    return {0, 0};
}

vsock::Ret getpeername(int fd, vsock::Addr* a) {
    auto sk = get(fd);
    if (!sk) return fail(vsock::kEbadf);
    sockaddr_in sa{};
    int len = sizeof sa;
    if (::getpeername(sk->s, reinterpret_cast<sockaddr*>(&sa), &len) != 0) return wsafail();
    *a = from_sa(sa);
    return {0, 0};
}

vsock::Ret poll(PollFd* fds, size_t n, int timeout_ms) {
    std::vector<WSAPOLLFD> w;
    std::vector<size_t> idx;
    for (size_t i = 0; i < n; ++i) {
        fds[i].revents = 0;
        if (fds[i].fd < 0) continue;
        auto sk = fds[i].fd >= kFdBase ? get(fds[i].fd) : nullptr;
        if (!sk) {
            if (fds[i].fd >= kFdBase) fds[i].revents = kPollNval;
            continue;
        }
        WSAPOLLFD p{};
        p.fd = sk->s;
        p.events = to_wsa_events(fds[i].events);
        w.push_back(p);
        idx.push_back(i);
    }
    if (w.empty()) {
        if (timeout_ms > 0) Sleep(static_cast<DWORD>(timeout_ms));
        return {0, 0};
    }
    const int r = WSAPoll(w.data(), static_cast<ULONG>(w.size()), timeout_ms < 0 ? -1 : timeout_ms);
    if (r == SOCKET_ERROR) return wsafail();
    int count = 0;
    for (size_t k = 0; k < w.size(); ++k) {
        fds[idx[k]].revents = from_wsa_events(w[k].revents);
        if (fds[idx[k]].revents) ++count;
    }
    return {count, 0};
}

vsock::Ret select(int nfds, uint64_t* rs, uint64_t* ws, uint64_t* xs, int timeout_ms) {
    fd_set r, w, x;
    FD_ZERO(&r);
    FD_ZERO(&w);
    FD_ZERO(&x);
    struct M {
        int fd;
        SOCKET s;
    };
    std::vector<M> m;
    auto scan = [&](const uint64_t* set, fd_set* out) {
        if (!set) return;
        for (int fd = kFdBase; fd < nfds && fd < 1024; ++fd) {
            if (!(set[fd >> 6] >> (fd & 63) & 1)) continue;
            auto sk = get(fd);
            if (!sk) continue;
            FD_SET(sk->s, out);
            m.push_back({fd, sk->s});
        }
    };
    scan(rs, &r);
    scan(ws, &w);
    scan(xs, &x);
    auto clear = [](uint64_t* set) {
        if (set) std::memset(set, 0, 16 * sizeof(uint64_t));
    };
    if (m.empty()) {
        if (timeout_ms > 0) Sleep(static_cast<DWORD>(timeout_ms));
        clear(rs);
        clear(ws);
        clear(xs);
        return {0, 0};
    }
    timeval tv{timeout_ms / 1000, (timeout_ms % 1000) * 1000};
    const int n = ::select(0, rs ? &r : nullptr, ws ? &w : nullptr, xs ? &x : nullptr, timeout_ms < 0 ? nullptr : &tv);
    if (n == SOCKET_ERROR) return wsafail();
    int count = 0;
    auto rebuild = [&](uint64_t* set, fd_set* in) {
        if (!set) return;
        uint64_t out[16] = {};
        for (const M& e : m)
            if ((set[e.fd >> 6] >> (e.fd & 63) & 1) && FD_ISSET(e.s, in) && !(out[e.fd >> 6] >> (e.fd & 63) & 1)) {
                out[e.fd >> 6] |= uint64_t{1} << (e.fd & 63);
                ++count;
            }
        std::memcpy(set, out, sizeof out);
    };
    rebuild(rs, &r);
    rebuild(ws, &w);
    rebuild(xs, &x);
    return {count, 0};
}

int pending(int fd) {
    auto sk = get(fd);
    if (!sk) return -1;
    u_long n = 0;
    if (ioctlsocket(sk->s, FIONREAD, &n) != 0) return -1;
    return static_cast<int>(n);
}

int wait_one(int fd, uint32_t events, int timeout_ms) {
    auto sk = get(fd);
    if (!sk) return -1;
    WSAPOLLFD p{};
    p.fd = sk->s;
    if (events & 1) p.events |= POLLRDNORM;
    if (events & 2) p.events |= POLLWRNORM;
    const int r = WSAPoll(&p, 1, timeout_ms < 0 ? -1 : timeout_ms);
    if (r == SOCKET_ERROR) return -1;
    if (r == 0) return 0;
    int out = 0;
    if (p.revents & (POLLRDNORM | POLLRDBAND | POLLHUP)) out |= 1;
    if (p.revents & POLLWRNORM) out |= 2;
    if (p.revents & (POLLERR | POLLNVAL)) out |= 4;
    return out;
}

int so_error(int fd) {
    auto sk = get(fd);
    if (!sk) return -1;
    int so = 0, len = sizeof so;
    if (::getsockopt(sk->s, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&so), &len) != 0) return -1;
    return static_cast<int>(lin(so));
}

#if !defined(_WIN32)
// The POSIX <winsock2.h> renames BSD calls with object-like macros (select -> nxos_select and so on; see its comment), and six of
// them renamed this file's own definitions too: above, these are host::nxos_select and the rest. The callers do not include that
// header and know them by the names in network_host.h.
#undef select
#undef recvfrom
#undef setsockopt
#undef getsockopt
#undef getsockname
#undef getpeername
vsock::Ret recvfrom(int fd, void* p, size_t n, int flags, vsock::Addr* from) { return nxos_recvfrom(fd, p, n, flags, from); }
vsock::Ret setsockopt(int fd, int level, int opt, const void* v, size_t n) { return nxos_setsockopt(fd, level, opt, v, n); }
vsock::Ret getsockopt(int fd, int level, int opt, void* v, size_t* n) { return nxos_getsockopt(fd, level, opt, v, n); }
vsock::Ret getsockname(int fd, vsock::Addr* a) { return nxos_getsockname(fd, a); }
vsock::Ret getpeername(int fd, vsock::Addr* a) { return nxos_getpeername(fd, a); }
vsock::Ret select(int nfds, uint64_t* r, uint64_t* w, uint64_t* x, int timeout_ms) { return nxos_select(nfds, r, w, x, timeout_ms); }
#endif

}  // namespace nxrt::services::netsvc::host
