// SPDX-License-Identifier: GPL-3.0-or-later
// relay_server.h: the sockets and threads of the embedded relay. What a message does is relay_rooms.cpp. Winsock.
#include "relay_server.h"

#include "nxrt/host_device.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <mstcpip.h>
#include <windows.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <thread>
#include <utility>

#include "nxrt/log.h"
#include "relay_rooms.h"
#include "relay_wire.h"
#include "win_sock.h"

#pragma comment(lib, "ws2_32.lib")

#ifndef SIO_UDP_CONNRESET
#define SIO_UDP_CONNRESET _WSAIOW(IOC_VENDOR, 12)   // mstcpip.h, hidden behind some SDK guards
#endif

namespace nxrt::vnet {
namespace {

using namespace relay_detail;
using namespace wire;

constexpr uint32_t kFramesPerSec = 2000;
constexpr auto kHelloTime = std::chrono::seconds(10);
constexpr DWORD kWriteTimeoutMs = 5000;

bool send_all(SOCKET s, const std::vector<uint8_t>& f) {
    size_t off = 0;
    while (off < f.size()) {
        const int k = ::send(s, reinterpret_cast<const char*>(f.data() + off), static_cast<int>(f.size() - off), 0);
        if (k <= 0) return false;
        off += static_cast<size_t>(k);
    }
    return true;
}

}  // namespace

struct RelayServer::Impl : Rooms {
    SOCKET listener = INVALID_SOCKET;
    std::atomic<bool> stopping{false};
    uint32_t next_id = 1;   // accept thread only

    std::thread accept_t, udp_t;
    struct Conn {
        std::thread t;
        std::shared_ptr<std::atomic<bool>> done;
    };
    std::mutex conns_mu;
    std::vector<Conn> conns;

    // ---- threads -----------------------------------------------------------------------------------------------------------------------
    // Writes queued frames until the queue is closed and empty (the client was removed) or a write fails (then the socket is shut so the
    // reader ends too).
    static void write_loop(Client& c) {
        for (;;) {
            std::vector<uint8_t> f;
            {
                std::unique_lock<std::mutex> lk(c.qmu);
                c.qcv.wait(lk, [&] { return c.qclosed || !c.q.empty(); });
                if (c.q.empty()) break;
                f = std::move(c.q.front());
                c.q.pop_front();
            }
            if (!send_all(c.sock, f)) {
                ::shutdown(c.sock, SD_BOTH);
                return;
            }
        }
        ::shutdown(c.sock, SD_SEND);
    }

    void serve(const std::shared_ptr<Client>& cp) {
        Client& c = *cp;
        std::thread writer([cp] { write_loop(*cp); });
        std::vector<uint8_t> buf, chunk(16 * 1024);
        buf.reserve(2 * kMaxFrame);
        const auto keepalive = std::chrono::milliseconds(opt.keepalive_ms);
        auto last = Clock::now(), window = last;
        const auto hello_by = last + kHelloTime;
        uint32_t frames = 0;
        bool hello_done = false;
        std::string why;
        for (;;) {
            if (stopping.load()) {
                why = "server stopped";
                break;
            }
            // every complete frame in the buffer
            Flow f;
            size_t used = 0;
            while (buf.size() - used >= 4) {
                const uint32_t len = static_cast<uint32_t>(get_le(buf.data() + used, 4));
                if (len == 0 || len > kMaxFrame) {
                    std::lock_guard<std::mutex> lk(mu);
                    queue(c, error_frame(kLobbyBadFrame, "Malformed message."));
                    f = {true, "bad frame header"};
                    break;
                }
                if (buf.size() - used < 4 + size_t{len}) break;
                const uint8_t type = buf[used + 4];
                const uint8_t* p = buf.data() + used + 5;
                used += 4 + size_t{len};
                last = Clock::now();
                if (last - window >= std::chrono::seconds(1)) window = last, frames = 0;
                if (++frames > kFramesPerSec) {
                    std::lock_guard<std::mutex> lk(mu);
                    queue(c, error_frame(kLobbyRate, "Too many messages; disconnected."));
                    f = {true, "rate limit"};
                    break;
                }
                f = hello_done ? handle(c, type, p, len - 1) : hello(c, type, p, len - 1, &hello_done);
                if (f.close) break;
            }
            buf.erase(buf.begin(), buf.begin() + static_cast<std::ptrdiff_t>(used));
            if (f.close) {
                why = f.why;
                break;
            }
            if (Clock::now() - last >= keepalive) {
                why = "keepalive timeout";
                break;
            }
            if (!hello_done && Clock::now() >= hello_by) {
                why = "no hello in time";
                break;
            }
            fd_set r;
            FD_ZERO(&r);
            FD_SET(c.sock, &r);
            timeval tv{0, 250000};
            const int k = ::select(0, &r, nullptr, nullptr, &tv);
            if (k < 0) {
                why = "connection lost";
                break;
            }
            if (k == 0) continue;
            const int got = ::recv(c.sock, reinterpret_cast<char*>(chunk.data()), static_cast<int>(chunk.size()), 0);
            if (got == 0) {
                why = "closed";
                break;
            }
            if (got < 0) {
                const int e = WSAGetLastError();
                if (e == WSAEWOULDBLOCK || e == WSAEINTR || e == WSAETIMEDOUT) continue;
                why = "connection lost";
                break;
            }
            buf.insert(buf.end(), chunk.data(), chunk.data() + got);
        }
        std::string closed;
        {
            std::lock_guard<std::mutex> lk(mu);
            closed = leave_room(c, !stopping.load());
            udp_revoke(c);
            clients.erase(c.id);
        }
        if (!closed.empty()) NXLOG_I("net", "relay: %s", closed.c_str());
        NXLOG_I("net", "relay: client %u disconnected: %s", c.id, why.c_str());
        {
            // the client is gone from the table, so nothing queues any more: the writer drains what is queued, sends FIN and ends
            std::lock_guard<std::mutex> q(c.qmu);
            c.qclosed = true;
            c.qcv.notify_all();
        }
        writer.join();
        // lingering close: read off what the peer still sends (briefly), else closing with unread input sends a RST that can destroy the
        // final ERROR before the peer reads it
        const auto end = Clock::now() + std::chrono::milliseconds(500);
        while (Clock::now() < end) {
            fd_set r;
            FD_ZERO(&r);
            FD_SET(c.sock, &r);
            timeval tv{0, 50000};
            const int k = ::select(0, &r, nullptr, nullptr, &tv);
            if (k < 0) break;
            if (k == 0) continue;
            if (::recv(c.sock, reinterpret_cast<char*>(chunk.data()), static_cast<int>(chunk.size()), 0) <= 0) break;
        }
        ::closesocket(c.sock);
    }

    void reap() {   // joins the client threads that ended
        std::lock_guard<std::mutex> lk(conns_mu);
        for (auto it = conns.begin(); it != conns.end();) {
            if (it->done->load()) {
                it->t.join();
                it = conns.erase(it);
            } else {
                ++it;
            }
        }
    }

    void admit(SOCKET s, uint32_t ip, uint16_t peer_port) {
        const BOOL one = TRUE;
        ::setsockopt(s, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&one), sizeof one);
        const DWORD sto = kWriteTimeoutMs;
        ::setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&sto), sizeof sto);
        auto c = std::make_shared<Client>();
        c->sock = s;
        c->ip = ip;
        {
            std::lock_guard<std::mutex> lk(mu);
            if (clients.size() < kMaxClients) {
                c->id = next_id++;
                clients[c->id] = c;
            }
        }
        if (!c->id) {
            NXLOG_I("net", "relay: refused %s: server full", addr_str(ip, peer_port).c_str());
            send_all(s, error_frame(kLobbyRoomFull, "The server is full."));
            ::shutdown(s, SD_SEND);
            ::closesocket(s);
            return;
        }
        NXLOG_I("net", "relay: client %u connected from %s", c->id, addr_str(ip, peer_port).c_str());
        auto done = std::make_shared<std::atomic<bool>>(false);
        std::lock_guard<std::mutex> lk(conns_mu);
        conns.push_back({std::thread([this, c, done] {
                             serve(c);
                             done->store(true);
                         }),
                         done});
    }

    void accept_loop() {
        while (!stopping.load()) {
            fd_set r;
            FD_ZERO(&r);
            FD_SET(listener, &r);
            timeval tv{0, 100000};
            if (::select(0, &r, nullptr, nullptr, &tv) > 0) {
                sockaddr_in peer{};
                int len = sizeof peer;
                const SOCKET s = ::accept(listener, reinterpret_cast<sockaddr*>(&peer), &len);
                if (s != INVALID_SOCKET) admit(s, ntohl(peer.sin_addr.s_addr), ntohs(peer.sin_port));
            }
            reap();
        }
    }

    // ---- UDP socket: the datagram path and discovery ----------------------------------------------------------------------------------
    // Every packet is checked before anything is sent: malformed, an unknown token, another IP than the token's TCP connection, or over
    // the token's rate: dropped without an answer. The answers (ACK to a valid HELLO, a discovery reply) are never longer than what came in.
    void udp_loop() {
        std::vector<uint8_t> buf(kUMaxPacket + 1);
        while (!stopping.load()) {
            fd_set r;
            FD_ZERO(&r);
            FD_SET(usock, &r);
            timeval tv{0, 100000};
            if (::select(0, &r, nullptr, nullptr, &tv) <= 0) continue;
            sockaddr_in from{};
            int fl = sizeof from;
            const int k = ::recvfrom(usock, reinterpret_cast<char*>(buf.data()), static_cast<int>(buf.size()), 0, reinterpret_cast<sockaddr*>(&from), &fl);
            if (k <= 0 || from.sin_family != AF_INET) continue;   // ICMP resets, an over-long packet (WSAEMSGSIZE): keep reading
            udp_packet(buf.data(), static_cast<size_t>(k), from);
        }
    }
};

// =============================================================================================================================================
// RelayServer
// =============================================================================================================================================

RelayServer::RelayServer(std::unique_ptr<Impl> im) : im_(std::move(im)) {}
RelayServer::~RelayServer() { stop(); }
uint16_t RelayServer::port() const { return im_->port; }
bool RelayServer::udp() const { return im_->usock != INVALID_SOCKET; }

std::unique_ptr<RelayServer> RelayServer::start(const RelayServerOptions& opt, std::string* why, bool* in_use) {
    if (in_use) *in_use = false;
    if (!ensure_winsock()) {
        if (why) *why = "Winsock unavailable";
        return nullptr;
    }
    // No SO_EXCLUSIVEADDRUSE: it fails the bind while connections of an earlier run sit in TIME_WAIT (a host restarting the game within a
    // minute could not host); Windows' default already refuses a second bind over a live socket.
    // Linux sockets (natively and under Wine): a listener bind fails on TIME_WAIT without SO_REUSEADDR, which there still refuses a live listener.
    auto bind_any = [&](SOCKET s, bool listener) {
        if (listener && host_is_linux()) {
            const BOOL on = TRUE;
            ::setsockopt(s, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&on), sizeof on);
        }
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_port = htons(opt.port);
        a.sin_addr.s_addr = htonl(INADDR_ANY);
        return ::bind(s, reinterpret_cast<const sockaddr*>(&a), sizeof a) == 0 ? 0 : WSAGetLastError();
    };
    const SOCKET l = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (l == INVALID_SOCKET) {
        if (why) *why = "no socket";
        return nullptr;
    }
    if (const int e = bind_any(l, true)) {
        ::closesocket(l);
        const bool taken = e == WSAEADDRINUSE || e == WSAEACCES;
        if (in_use) *in_use = taken;
        if (why) *why = taken ? "port " + std::to_string(opt.port) + " is in use" : "cannot open port " + std::to_string(opt.port) + " (error " + std::to_string(e) + ")";
        return nullptr;
    }
    if (::listen(l, SOMAXCONN) != 0) {
        const int e = WSAGetLastError();
        ::closesocket(l);
        if (why) *why = "cannot listen on port " + std::to_string(opt.port) + " (error " + std::to_string(e) + ")";
        return nullptr;
    }
    auto im = std::make_unique<Impl>();
    im->opt = opt;
    im->listener = l;
    im->port = opt.port;
    if (opt.udp) {
        // UDP on the same port. A failure (port taken by another program) only costs the UDP path and discovery.
        const SOCKET u = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        int e = u == INVALID_SOCKET ? -1 : bind_any(u, false);
        if (!e) {
            BOOL off = FALSE;   // no WSAECONNRESET on recvfrom for an ICMP port-unreachable from an earlier send
            DWORD got = 0;
            ::WSAIoctl(u, SIO_UDP_CONNRESET, &off, sizeof off, nullptr, 0, &got, nullptr, nullptr);
            im->usock = u;
        } else {
            if (u != INVALID_SOCKET) ::closesocket(u);
            NXLOG_W("net", "relay: UDP port %u unavailable (error %d): datagrams go over TCP and LAN discovery cannot find this relay", opt.port, e);
        }
    }
    Impl* p = im.get();
    p->accept_t = std::thread([p] { p->accept_loop(); });
    if (p->usock != INVALID_SOCKET) p->udp_t = std::thread([p] { p->udp_loop(); });
    NXLOG_I("net", "relay: listening on 0.0.0.0:%u (TCP%s)", opt.port, p->usock != INVALID_SOCKET ? " and UDP" : "");
    return std::unique_ptr<RelayServer>(new RelayServer(std::move(im)));
}

void RelayServer::stop() {
    if (!im_ || !im_->accept_t.joinable()) return;
    {
        std::lock_guard<std::mutex> lk(im_->mu);
        for (const auto& [id, c] : im_->clients) {
            if (!c->room) continue;
            Out f(kLeft);
            f.u16(static_cast<uint16_t>(LeftReason::Shutdown));
            Impl::queue(*c, f.finish());
        }
        im_->stopping.store(true);
    }
    im_->accept_t.join();
    if (im_->udp_t.joinable()) im_->udp_t.join();
    std::vector<Impl::Conn> conns;
    {
        std::lock_guard<std::mutex> lk(im_->conns_mu);
        conns.swap(im_->conns);
    }
    for (auto& c : conns) c.t.join();   // each reader sees the stop within 250 ms, drains its writer and closes
    ::closesocket(im_->listener);
    if (im_->usock != INVALID_SOCKET) ::closesocket(im_->usock);
    im_->listener = im_->usock = INVALID_SOCKET;
    NXLOG_I("net", "relay: stopped");
}

}  // namespace nxrt::vnet
