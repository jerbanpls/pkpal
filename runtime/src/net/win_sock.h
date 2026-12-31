// SPDX-License-Identifier: GPL-3.0-or-later
// Winsock start-up for every socket user in net/ (TCP client, UDP datagram path, LAN discovery, the embedded relay server): one WSAStartup for
// the process, never undone. And what every TCP connection here needs whoever made it: no signal from a closed peer, a connect with a
// deadline, an end to a silent peer.
#pragma once
#include <winsock2.h>
#include <ws2tcpip.h>

#include <mutex>

namespace nxrt::vnet {

inline bool ensure_winsock() {
    static std::once_flag once;
    static bool ok = false;
    std::call_once(once, [] {
        WSADATA wd;
        ok = WSAStartup(MAKEWORD(2, 2), &wd) == 0;
    });
    return ok;
}

// A send on a connection the peer has closed: Winsock fails it, a BSD stack also raises SIGPIPE, which ends the process. Linux is told
// per send (kSendFlags), macOS per socket (no_sigpipe); on Windows both are nothing.
#if defined(MSG_NOSIGNAL)
constexpr int kSendFlags = MSG_NOSIGNAL;
#else
constexpr int kSendFlags = 0;
#endif

inline void no_sigpipe(SOCKET s) {
#if defined(SO_NOSIGPIPE)
    const int one = 1;
    ::setsockopt(s, SOL_SOCKET, SO_NOSIGPIPE, reinterpret_cast<const char*>(&one), sizeof one);
#else
    (void)s;
#endif
}

inline void set_nonblock(SOCKET s, bool on) {
    u_long v = on ? 1 : 0;
    ioctlsocket(s, FIONBIO, &v);
}

// 0 when connected within timeout_ms, else the Winsock error. The socket is blocking afterwards.
inline int connect_within(SOCKET s, const sockaddr* to, int to_len, int timeout_ms) {
    set_nonblock(s, true);
    int e = ::connect(s, to, to_len) == 0 ? 0 : WSAGetLastError();
    // Winsock says a non-blocking connect is under way with WSAEWOULDBLOCK, a BSD stack (Linux, Android: the POSIX <winsock2.h>)
    // with EINPROGRESS; taking only the first made every dial there that was not answered at once fail.
    if (e == WSAEWOULDBLOCK || e == WSAEINPROGRESS) {
        fd_set w, x;
        FD_ZERO(&w);
        FD_ZERO(&x);
        FD_SET(s, &w);
        FD_SET(s, &x);
        timeval tv{timeout_ms / 1000, (timeout_ms % 1000) * 1000};
        const int n = ::select(0, nullptr, &w, &x, &tv);
        if (n == 0) e = WSAETIMEDOUT;
        else if (n < 0) e = WSAGetLastError();
        else {
            int so = 0, len = sizeof so;
            getsockopt(s, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&so), &len);
            e = FD_ISSET(s, &x) && so == 0 ? WSAECONNREFUSED : so;
        }
    }
    set_nonblock(s, false);
    return e;
}

// A game connection, dialled or accepted: small packets at once, sends with a deadline, and a peer that vanished without a word (Wi-Fi
// gone, power off) is noticed after about half a minute instead of never.
inline void tune_connection(SOCKET s, int send_timeout_ms) {
    const auto opt = [s](int level, int name, int value) { ::setsockopt(s, level, name, reinterpret_cast<const char*>(&value), sizeof value); };
    opt(IPPROTO_TCP, TCP_NODELAY, 1);
    const DWORD sto = static_cast<DWORD>(send_timeout_ms);
    ::setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&sto), sizeof sto);
    no_sigpipe(s);
    opt(SOL_SOCKET, SO_KEEPALIVE, 1);
#if defined(TCP_KEEPIDLE)
    opt(IPPROTO_TCP, TCP_KEEPIDLE, 15);
#elif defined(TCP_KEEPALIVE)
    opt(IPPROTO_TCP, TCP_KEEPALIVE, 15);
#endif
#if defined(TCP_KEEPINTVL) && defined(TCP_KEEPCNT)
    opt(IPPROTO_TCP, TCP_KEEPINTVL, 5);
    opt(IPPROTO_TCP, TCP_KEEPCNT, 4);
#endif
    // Keepalive waits while something sent has no answer yet, and there Linux and macOS would try again for many minutes: the same half
    // minute. Windows gives up by itself in that time.
#if defined(TCP_USER_TIMEOUT)
    opt(IPPROTO_TCP, TCP_USER_TIMEOUT, 35000);   // milliseconds
#elif defined(TCP_RXT_CONNDROPTIME)
    opt(IPPROTO_TCP, TCP_RXT_CONNDROPTIME, 35);   // seconds
#endif
}

}  // namespace nxrt::vnet
