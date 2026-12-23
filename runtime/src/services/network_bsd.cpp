// SPDX-License-Identifier: GPL-3.0-or-later
// bsd (bsd:u, bsd:s, bsd:a): the socket layer, a thin adapter over host sockets (network_host.h) and the vsock table. See network.cpp.
#include "network_internal.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <functional>
#include <initializer_list>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "nxrt/config.h"
#include "nxrt/kernel.h"
#include "nxrt/log.h"
#include "../net/vnet.h"
#include "../net/vsock.h"
#include "ldn_backend.h"
#include "ldn_protocol.h"
#include "services_internal.h"
#include "network_cloud.h"

namespace nxrt::services::netsvc {

namespace {

// =============================================================================================================================================
// bsd: bsd:u, bsd:s, bsd:a (IClient). Switchbrew "Sockets services". The UDP commands are a thin adapter over the vsock socket table
// (net/vsock.h: UDP datagrams on the vnet link ldn brings up); SOCK_STREAM and the other domains still answer ENETDOWN, and every other
// socket-level command returns -1 with errno ENETDOWN, or the success pair where the command is a control call. bsdcfg has an empty
// command table (ScarletNX bsd.swipc).
// Layouts from libnx nx/source/services/bsd.c (ISC) and Ryujinx Sockets/Bsd/IClient.cs (MIT): input (i32 fd, i32 flags/level/...) raw;
// data and addresses in AutoSelect buffers (type 0x21 in = A or X, 0x22 out = B or C: input()/output() take either); output (i32 ret,
// u32 errno), then u32 addrlen / optlen for RecvFrom, GetSockName, GetPeerName and GetSockOpt. The socket table is process-wide (every
// bsd session sees the same descriptors).
// sockaddr_in on the Switch is FreeBSD's: u8 sin_len (16), u8 sin_family (AF_INET 2), be16 port, be32 address, 8 zero bytes.
// =============================================================================================================================================

constexpr size_t kSockaddrSize = 16;
constexpr int kBsdONonblock = 4;   // vsock::kONonblock is Linux's

// (i32 ret, u32 errno) and the optional trailing u32.
uint32_t bsd_ret(ipc::Outgoing& rsp, const vsock::Ret& r) {
    rsp.put(r.ret);
    rsp.put(r.err);
    return 0;
}

// Reads a sockaddr_in from an input buffer. 0 or an errno (EINVAL: too short, EAFNOSUPPORT: not AF_INET).
uint32_t read_sockaddr(const ipc::GuestBuffer& b, vsock::Addr& a) {
    uint8_t sa[kSockaddrSize] = {};
    if (buf_read(b, sa, sizeof sa) < 8) return vsock::kEinval;
    if (sa[1] != vsock::kAfInet) return vsock::kEafnosupport;
    a.port = static_cast<uint16_t>((sa[2] << 8) | sa[3]);
    a.ip = (uint32_t{sa[4]} << 24) | (uint32_t{sa[5]} << 16) | (uint32_t{sa[6]} << 8) | sa[7];
    return 0;
}

// Writes a sockaddr_in to an output buffer; returns the bytes written (the addrlen answer).
uint32_t write_sockaddr(const ipc::GuestBuffer& b, const vsock::Addr& a) {
    const uint8_t sa[kSockaddrSize] = {static_cast<uint8_t>(kSockaddrSize), static_cast<uint8_t>(vsock::kAfInet),
                                       static_cast<uint8_t>(a.port >> 8), static_cast<uint8_t>(a.port),
                                       static_cast<uint8_t>(a.ip >> 24), static_cast<uint8_t>(a.ip >> 16),
                                       static_cast<uint8_t>(a.ip >> 8), static_cast<uint8_t>(a.ip)};
    return static_cast<uint32_t>(buf_write(b, sa, sizeof sa));
}

// A command whose sockaddr input failed to parse answers -1 with that errno, unless the descriptor is bad (EBADF comes first).
vsock::Ret addr_fail(int fd, uint32_t e) { return {-1, vsock::stack().is_socket(fd) ? e : vsock::kEbadf}; }

uint32_t bsd_send(ipc::Outgoing& rsp, int fd, int flags, const ipc::GuestBuffer& data, const vsock::Addr* to) {
    return bsd_ret(rsp, vsock::stack().sendto(fd, buf_ptr(data), static_cast<size_t>(data.size), flags, to));
}

uint32_t bsd_recv(ipc::Outgoing& rsp, int fd, int flags, const ipc::GuestBuffer& data, vsock::Addr* from) {
    return bsd_ret(rsp, vsock::stack().recvfrom(fd, buf_mut(data), static_cast<size_t>(data.size), flags, from));
}

// ---- Poll and Select -----------------------------------------------------------------------------------------------------------------------
// Over the vsock table (Link Play through a relay): a set that names one of its sockets waits on the table. A set with a host socket goes
// to the host table; any other keeps the offline answer (-1, ENETDOWN).
constexpr int16_t kPollIn = 0x1, kPollOut = 0x4, kPollNval = 0x20, kPollRdNorm = 0x40;   // FreeBSD's, as the Switch uses them
constexpr uint32_t kMaxPollFds = 4096;
constexpr int kFdSetBits = 1024;

// A datagram is waiting (or the socket is shut down for reading): what a receive would find, without taking it.
bool vsock_readable(int fd) {
    return vsock::stack().recvfrom(fd, nullptr, 0, vsock::kMsgPeek | vsock::kMsgDontwait, nullptr).err != vsock::kEagain;
}

// Asks `ready` (how many descriptors are ready) until one is or timeout_ms has passed (negative: no limit, as the caller asked).
int wait_ready(int timeout_ms, const std::function<int()>& ready) {
    const auto start = std::chrono::steady_clock::now();
    for (;;) {
        const int n = ready();
        if (n || timeout_ms == 0) return n;
        if (timeout_ms > 0 && std::chrono::steady_clock::now() - start >= std::chrono::milliseconds(timeout_ms)) return 0;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
}

int vsock_poll(host::PollFd* fds, size_t count, int timeout_ms) {
    return wait_ready(timeout_ms, [&] {
        int n = 0;
        for (size_t i = 0; i < count; ++i) {
            host::PollFd& p = fds[i];
            p.revents = 0;
            if (p.fd < 0) continue;
            const int16_t read = p.events & (kPollIn | kPollRdNorm);
            if (!vsock::stack().is_socket(p.fd)) p.revents = kPollNval;
            else p.revents = static_cast<int16_t>((p.events & kPollOut) | (read && vsock_readable(p.fd) ? read : 0));   // a send never waits
            n += p.revents != 0;
        }
        return n;
    });
}

using FdSet = uint64_t[kFdSetBits / 64];
bool in_set(const FdSet& s, int fd) { return s[fd >> 6] >> (fd & 63) & 1; }

// sets: read, write, except (in and out). A descriptor that is no socket: EBADF.
vsock::Ret vsock_select(int nfds, FdSet (&sets)[3], int timeout_ms) {
    FdSet out[3];
    bool bad = false;
    const int n = wait_ready(timeout_ms, [&] {
        int ready = 0;
        std::memset(out, 0, sizeof out);
        for (int fd = 0; fd < nfds; ++fd) {
            const bool rd = in_set(sets[0], fd), wr = in_set(sets[1], fd);
            if (!rd && !wr && !in_set(sets[2], fd)) continue;
            if (!vsock::stack().is_socket(fd)) {
                bad = true;
                return 1;
            }
            const uint64_t bit = uint64_t{1} << (fd & 63);
            if (rd && vsock_readable(fd)) out[0][fd >> 6] |= bit, ++ready;
            if (wr) out[1][fd >> 6] |= bit, ++ready;   // a send never waits
        }
        return ready;
    });
    if (bad) return {-1, vsock::kEbadf};
    std::memcpy(sets, out, sizeof out);
    return {n, 0};
}

// Poll (libnx bsdPoll: u32 nfds, s32 timeout; the pollfd array in buffer 0 in and out, 8 bytes each: i32 fd, i16 events, i16 revents).
uint32_t bsd_poll(ipc::Incoming& req, ipc::Outgoing& rsp) {
    const uint32_t nfds = req.read<uint32_t>(0);
    const int32_t timeout = req.read<int32_t>(4);
    std::vector<host::PollFd> fds(nfds <= kMaxPollFds ? nfds : 0);
    const uint64_t want = fds.size() * sizeof(host::PollFd);
    if (fds.empty() || buf_read(req.input(0), fds.data(), want) != want) return bsd_ret(rsp, {-1, kBsdNetDown});
    vsock::Ret r{-1, kBsdNetDown};
    if (host::any_host_fd(fds.data(), fds.size())) {
        r = host::poll(fds.data(), fds.size(), timeout);
    } else if (std::any_of(fds.begin(), fds.end(), [](const host::PollFd& p) { return vsock::stack().is_socket(p.fd); })) {
        r = {vsock_poll(fds.data(), fds.size(), timeout), 0};
    }
    if (!r.err) buf_write(req.output(0), fds.data(), want);
    return bsd_ret(rsp, r);
}

// Select (libnx bsdSelect: u32 nfds, timeval {i64 sec, i64 usec} at 8, bool null-timeout at 0x18; the read, write and except fd_sets
// (1024 bits) in buffers 0..2 in and 0..2 out, an absent set as an empty buffer).
uint32_t bsd_select(ipc::Incoming& req, ipc::Outgoing& rsp) {
    const int32_t nfds = std::min(req.read<int32_t>(0), kFdSetBits);
    const int64_t sec = req.read<int64_t>(8), usec = req.read<int64_t>(0x10);
    const bool no_timeout = req.read<uint8_t>(0x18) != 0;
    FdSet sets[3] = {};
    bool have[3] = {}, on_host = false, on_vsock = false;
    for (int k = 0; k < 3; ++k) {
        const ipc::GuestBuffer b = req.input(static_cast<size_t>(k));
        if (!b.addr || !b.size) continue;
        have[k] = true;
        buf_read(b, sets[k], sizeof sets[k]);
        for (int fd = 0; fd < nfds; ++fd) {
            if (!in_set(sets[k], fd)) continue;
            on_host = on_host || host::is_host_fd(fd);
            on_vsock = on_vsock || vsock::stack().is_socket(fd);
        }
    }
    const int ms = no_timeout ? -1 : static_cast<int>(std::min<int64_t>(sec * 1000 + usec / 1000, 0x7fffffff));
    vsock::Ret r{-1, kBsdNetDown};
    if (on_host) r = host::select(nfds, have[0] ? sets[0] : nullptr, have[1] ? sets[1] : nullptr, have[2] ? sets[2] : nullptr, ms);
    else if (on_vsock) r = vsock_select(nfds, sets, ms);
    if (!r.err)
        for (int k = 0; k < 3; ++k)
            if (have[k]) buf_write(req.output(static_cast<size_t>(k)), sets[k], sizeof sets[k]);
    return bsd_ret(rsp, r);
}

void add_bsd_udp(ipc::Service& s) {
    auto socket = [](ipc::Incoming& req, ipc::Outgoing& rsp) -> uint32_t {
        const int domain = req.read<int32_t>(0), type = req.read<int32_t>(4), proto = req.read<int32_t>(8);
        // Link Play through a relay first: a datagram socket made while its session is started is the game's local play, which only the
        // vsock table carries. Cloud Islands took every datagram socket before it, so with its switch on a visitor's join timed out (#1137).
        if (domain == vsock::kAfInet && (type & 0xFFFF) == vsock::kSockDgram && ldn_impl::session_started(ldn_impl::Protocol::Linkplay))
            return bsd_ret(rsp, vsock::stack().socket(domain, type, proto));
        if (host::on() && domain == vsock::kAfInet && ((type & 0xFFFF) == vsock::kSockStream || (type & 0xFFFF) == vsock::kSockDgram))
            return bsd_ret(rsp, host::socket(domain, type, proto));
        return bsd_ret(rsp, vsock::stack().socket(domain, type, proto));
    };
    cmd(s, "bsd", 2, "Socket", socket);
    cmd(s, "bsd", 3, "SocketExempt", socket);
    cmd(s, "bsd", 8, "Recv", [](ipc::Incoming& req, ipc::Outgoing& rsp) -> uint32_t {
    if (host::is_dgram(req.read<int32_t>(0))) return bsd_ret(rsp, host::recvfrom(req.read<int32_t>(0), buf_mut(req.output(0)), static_cast<size_t>(req.output(0).size), req.read<int32_t>(4), nullptr));
    if (host::is_host_fd(req.read<int32_t>(0))) return bsd_ret(rsp, host::recv(req.read<int32_t>(0), buf_mut(req.output(0)), static_cast<size_t>(req.output(0).size), req.read<int32_t>(4)));
        return bsd_recv(rsp, req.read<int32_t>(0), req.read<int32_t>(4), req.output(0), nullptr);
    });
    cmd(s, "bsd", 9, "RecvFrom", [](ipc::Incoming& req, ipc::Outgoing& rsp) -> uint32_t {
    if (host::is_host_fd(req.read<int32_t>(0))) {
            if (host::is_dgram(req.read<int32_t>(0))) {
                vsock::Addr hfrom;
                const vsock::Ret hr = host::recvfrom(req.read<int32_t>(0), buf_mut(req.output(0)), static_cast<size_t>(req.output(0).size),
                                                      req.read<int32_t>(4), &hfrom);
                bsd_ret(rsp, hr);
                rsp.put(hr.err ? uint32_t{0} : write_sockaddr(req.output(1), hfrom));
                return 0;
            }
            bsd_ret(rsp, host::recv(req.read<int32_t>(0), buf_mut(req.output(0)), static_cast<size_t>(req.output(0).size), req.read<int32_t>(4)));
            rsp.put(uint32_t{0});
            return 0;
        }
        vsock::Addr from;
        const vsock::Ret r = vsock::stack().recvfrom(req.read<int32_t>(0), buf_mut(req.output(0)), static_cast<size_t>(req.output(0).size),
                                                     req.read<int32_t>(4), &from);
        bsd_ret(rsp, r);
        rsp.put(r.err ? uint32_t{0} : write_sockaddr(req.output(1), from));
        return 0;
    });
    cmd(s, "bsd", 10, "Send", [](ipc::Incoming& req, ipc::Outgoing& rsp) -> uint32_t {
    if (host::is_dgram(req.read<int32_t>(0))) return bsd_ret(rsp, host::sendto(req.read<int32_t>(0), buf_ptr(req.input(0)), static_cast<size_t>(req.input(0).size), req.read<int32_t>(4), nullptr));
    if (host::is_host_fd(req.read<int32_t>(0))) return bsd_ret(rsp, host::send(req.read<int32_t>(0), buf_ptr(req.input(0)), static_cast<size_t>(req.input(0).size), req.read<int32_t>(4)));
        return bsd_send(rsp, req.read<int32_t>(0), req.read<int32_t>(4), req.input(0), nullptr);
    });
    cmd(s, "bsd", 11, "SendTo", [](ipc::Incoming& req, ipc::Outgoing& rsp) -> uint32_t {
        const int fd = req.read<int32_t>(0);
        if (host::is_dgram(fd)) {
            vsock::Addr hto;
            const bool have = read_sockaddr(req.input(1), hto) == 0;
            return bsd_ret(rsp, host::sendto(fd, buf_ptr(req.input(0)), static_cast<size_t>(req.input(0).size), req.read<int32_t>(4), have ? &hto : nullptr));
        }
        if (host::is_host_fd(fd)) return bsd_ret(rsp, host::send(fd, buf_ptr(req.input(0)), static_cast<size_t>(req.input(0).size), req.read<int32_t>(4)));
        vsock::Addr to;
        if (const uint32_t e = read_sockaddr(req.input(1), to)) return bsd_ret(rsp, addr_fail(fd, e));
        ask_connect(to);
        return bsd_send(rsp, fd, req.read<int32_t>(4), req.input(0), &to);
    });
    cmd(s, "bsd", 13, "Bind", [](ipc::Incoming& req, ipc::Outgoing& rsp) -> uint32_t {
        const int fd = req.read<int32_t>(0);
        if (host::is_host_fd(fd)) {
            vsock::Addr ha;
            if (const uint32_t e = read_sockaddr(req.input(0), ha)) return bsd_ret(rsp, {-1, e});
            return bsd_ret(rsp, host::bind(fd, ha));
        }
        vsock::Addr a;
        if (const uint32_t e = read_sockaddr(req.input(0), a)) return bsd_ret(rsp, addr_fail(fd, e));
        return bsd_ret(rsp, vsock::stack().bind(fd, a));
    });
    cmd(s, "bsd", 14, "Connect", [](ipc::Incoming& req, ipc::Outgoing& rsp) -> uint32_t {
        const int fd = req.read<int32_t>(0);
        vsock::Addr a;
        if (read_sockaddr(req.input(0), a) == 0) ask_connect(a);
        if (host::is_host_fd(fd)) {
            if (const uint32_t e = read_sockaddr(req.input(0), a)) return bsd_ret(rsp, {-1, e});
            return bsd_ret(rsp, host::connect(fd, cloud::enabled() ? cloud::connect_target(fd, a) : a));
        }
        if (const uint32_t e = read_sockaddr(req.input(0), a)) return bsd_ret(rsp, addr_fail(fd, e));
        return bsd_ret(rsp, vsock::stack().connect(fd, a));
    });
    auto name = [](bool peer) {
        return [peer](ipc::Incoming& req, ipc::Outgoing& rsp) -> uint32_t {
            vsock::Addr a;
            const int fd = req.read<int32_t>(0);
            if (host::is_host_fd(fd)) {
                const vsock::Ret hr = peer ? host::getpeername(fd, &a) : host::getsockname(fd, &a);
                bsd_ret(rsp, hr);
                rsp.put(hr.err ? uint32_t{0} : write_sockaddr(req.output(0), a));
                return 0;
            }
            const vsock::Ret r = peer ? vsock::stack().getpeername(fd, &a) : vsock::stack().getsockname(fd, &a);
            bsd_ret(rsp, r);
            rsp.put(r.err ? uint32_t{0} : write_sockaddr(req.output(0), a));
            return 0;
        };
    };
    cmd(s, "bsd", 15, "GetPeerName", name(true));
    cmd(s, "bsd", 16, "GetSockName", name(false));
    cmd(s, "bsd", 17, "GetSockOpt", [](ipc::Incoming& req, ipc::Outgoing& rsp) -> uint32_t {
        const ipc::GuestBuffer out = req.output(0);
        if (host::is_host_fd(req.read<int32_t>(0))) {
            size_t hn = static_cast<size_t>(out.size);
            const vsock::Ret hr = host::getsockopt(req.read<int32_t>(0), req.read<int32_t>(4), req.read<int32_t>(8), buf_mut(out), &hn);
            bsd_ret(rsp, hr);
            rsp.put(hr.err ? uint32_t{0} : static_cast<uint32_t>(hn));
            return 0;
        }
        size_t n = static_cast<size_t>(out.size);
        const vsock::Ret r = vsock::stack().getsockopt(req.read<int32_t>(0), req.read<int32_t>(4), req.read<int32_t>(8), buf_mut(out), &n);
        bsd_ret(rsp, r);
        rsp.put(r.err ? uint32_t{0} : static_cast<uint32_t>(n));
        return 0;
    });
    cmd(s, "bsd", 20, "Fcntl", [](ipc::Incoming& req, ipc::Outgoing& rsp) -> uint32_t {
    if (host::is_host_fd(req.read<int32_t>(0))) return bsd_ret(rsp, host::fcntl(req.read<int32_t>(0), req.read<int32_t>(4), req.read<int32_t>(8)));
        // FreeBSD's O_NONBLOCK counts like Linux's, and both read back, as host sockets do
        int arg = req.read<int32_t>(8);
        if (arg & kBsdONonblock) arg |= vsock::kONonblock;
        vsock::Ret r = vsock::stack().fcntl(req.read<int32_t>(0), req.read<int32_t>(4), arg);
        if (req.read<int32_t>(4) == vsock::kFGetFl && !r.err && (r.ret & vsock::kONonblock)) r.ret |= kBsdONonblock;
        return bsd_ret(rsp, r);
    });
    cmd(s, "bsd", 21, "SetSockOpt", [](ipc::Incoming& req, ipc::Outgoing& rsp) -> uint32_t {
        const ipc::GuestBuffer in = req.input(0);
        if (host::is_host_fd(req.read<int32_t>(0)))
            return bsd_ret(rsp, host::setsockopt(req.read<int32_t>(0), req.read<int32_t>(4), req.read<int32_t>(8), buf_ptr(in), static_cast<size_t>(in.addr ? in.size : 0)));
        return bsd_ret(rsp, vsock::stack().setsockopt(req.read<int32_t>(0), req.read<int32_t>(4), req.read<int32_t>(8), buf_ptr(in),
                                                      static_cast<size_t>(in.size)));
    });
    cmd(s, "bsd", 22, "Shutdown", [](ipc::Incoming& req, ipc::Outgoing& rsp) -> uint32_t {
    if (host::is_host_fd(req.read<int32_t>(0))) return bsd_ret(rsp, host::shutdown(req.read<int32_t>(0), req.read<int32_t>(4)));
        return bsd_ret(rsp, vsock::stack().shutdown(req.read<int32_t>(0), req.read<int32_t>(4)));
    });
    cmd(s, "bsd", 24, "Write", [](ipc::Incoming& req, ipc::Outgoing& rsp) -> uint32_t {
    if (host::is_dgram(req.read<int32_t>(0))) return bsd_ret(rsp, host::sendto(req.read<int32_t>(0), buf_ptr(req.input(0)), static_cast<size_t>(req.input(0).size), 0, nullptr));
    if (host::is_host_fd(req.read<int32_t>(0))) return bsd_ret(rsp, host::send(req.read<int32_t>(0), buf_ptr(req.input(0)), static_cast<size_t>(req.input(0).size), 0));
        return bsd_send(rsp, req.read<int32_t>(0), 0, req.input(0), nullptr);
    });
    cmd(s, "bsd", 25, "Read", [](ipc::Incoming& req, ipc::Outgoing& rsp) -> uint32_t {
    if (host::is_dgram(req.read<int32_t>(0))) return bsd_ret(rsp, host::recvfrom(req.read<int32_t>(0), buf_mut(req.output(0)), static_cast<size_t>(req.output(0).size), 0, nullptr));
    if (host::is_host_fd(req.read<int32_t>(0))) return bsd_ret(rsp, host::recv(req.read<int32_t>(0), buf_mut(req.output(0)), static_cast<size_t>(req.output(0).size), 0));
        return bsd_recv(rsp, req.read<int32_t>(0), 0, req.output(0), nullptr);
    });
    cmd(s, "bsd", 26, "Close", [](ipc::Incoming& req, ipc::Outgoing& rsp) -> uint32_t {
    if (host::is_host_fd(req.read<int32_t>(0))) return bsd_ret(rsp, host::close(req.read<int32_t>(0)));
        return bsd_ret(rsp, vsock::stack().close(req.read<int32_t>(0)));
    });
    cmd(s, "bsd", 5, "Select", bsd_select);
    cmd(s, "bsd", 6, "Poll", bsd_poll);
}

}  // namespace

std::shared_ptr<ipc::Service> make_bsd() {
    return make_iface("nn::socket::sf::IClient", [](ipc::Service& s) {
        cmd(s, "bsd", 0, "RegisterClient", [](ipc::Incoming& req, ipc::Outgoing& rsp) -> uint32_t {
            close_copied(req);                  // the transfer memory is not used
            rsp.put(static_cast<uint32_t>(0));
            return 0;
        });
        add_bsd_udp(s);
        rows(s, "bsd", {
            {1, "StartMonitoring", K::Ok},
            {4, "Open", K::Errno},
            {12, "Accept", K::Errno, 0, 1},
            {18, "Listen", K::Errno},
            {19, "Ioctl", K::Errno},
            {23, "ShutdownAllSockets", K::Errno},
            {27, "DuplicateSocket", K::Errno},
            {28, "GetResourceStatistics", K::Zeros, 0, 8},
            {32, "RegisterResourceStatisticsName", K::U32, 0},
            {33, "RegisterClientShared", K::U32, 0},
            {34, "GetSocketStatistics", K::Errno},
            {35, "NifIoctl", K::Errno},
            {36, "Cmd36", K::U32, 0},            // Switchbrew: 4 bytes out, stubbed to 0 on NX
            {37, "SetSocketBufferAttribute", K::Errno},
            {38, "Cmd38", K::Errno},            // no name in Switchbrew's table
            {39, "NoSfEventFd", K::Errno},
            {40, "ShutdownAllSockets", K::Errno},
            {41, "Cmd41", K::Errno},
            {42, "SendMMsgNoMem", K::Errno},
            {43, "RecvMMsgNoMem", K::Errno},
            {44, "Cmd44", K::Errno},
            {200, "SetThreadCoreMask", K::Ok},
            {201, "GetThreadCoreMask", K::U32, 0},
        });
        // Sysctl, EventFd and the message commands work with host sockets only (host::on()); without them they answer that the network is down.
        // EventFd (u64 initial value, i32 flags): the SDK's gRPC wake-up descriptor; the game aborts without it
        cmd(s, "bsd", 31, "EventFd", [](ipc::Incoming& req, ipc::Outgoing& rsp) -> uint32_t {
            if (cloud::enabled()) cloud::patch_fiber_dispatch();   // the SDK asks for it right before it starts its fibers
            return bsd_ret(rsp, host::eventfd(req.read<uint64_t>(8), req.read<int32_t>(0)));   // (u32 flags, pad, u64 initial value)
        });
        // Sysctl (name: ints, new value; old value out) -> (ret, errno, u32 old length). The SDK's nn::socket::GetIfAddrs asks
        // {CTL_NET 4, PF_ROUTE 17, 0, 0, NET_RT_IFLISTL 5, 0} twice (length, then data) before the game's peer-to-peer code opens
        // its UDP sockets. The answer is FreeBSD 10's: one if_msghdrl (RTM_IFINFO, RTA_IFP + sockaddr_dl) and one ifa_msghdrl
        // (RTM_NEWADDR, netmask + address + broadcast) for a single interface "wl0" that carries this PC's IPv4 address. Layout
        // read from the 2.0.1a sdk (nn::socket::detail::GetIfAddrs, sdk+0x17a320): version byte 5 at +2, type at +3, addrs at
        // +4, flags at +8, index at +0xc, header length at +0x10, if_data offset at +0x12, if_data's length in its byte 7.
        cmd(s, "bsd", 7, "Sysctl", [](ipc::Incoming& req, ipc::Outgoing& rsp) -> uint32_t {
            if (!host::on()) {
                bsd_ret(rsp, {-1, kBsdNetDown});
                rsp.put(uint32_t{0});
                return 0;
            }
            int32_t mib[8] = {};
            const size_t nb = buf_read(req.input(0), mib, sizeof mib);
            NXLOG_D("net", "cloud: sysctl {%d, %d, %d, %d, %d, %d} (%zu ints), old value buffer %llu bytes", mib[0], mib[1], mib[2], mib[3],
                    mib[4], mib[5], nb / 4, static_cast<unsigned long long>(req.output(0).addr ? req.output(0).size : 0));
            if (!(mib[0] == 4 && mib[1] == 17 && (mib[4] == 5 || mib[4] == 3))) {
                bsd_ret(rsp, {-1, 2});   // ENOENT
                rsp.put(uint32_t{0});
                return 0;
            }
            const uint32_t ip = host::local_ip(), mask = 0xFFFFFF00u, brd = ip | ~mask;
            const uint32_t kData = 0x98, kHdr = 0x18 + kData;
            std::vector<uint8_t> v;
            auto put16 = [&](size_t at, uint16_t x) { v[at] = static_cast<uint8_t>(x); v[at + 1] = static_cast<uint8_t>(x >> 8); };
            auto put32 = [&](size_t at, uint32_t x) { put16(at, static_cast<uint16_t>(x)); put16(at + 2, static_cast<uint16_t>(x >> 16)); };
            auto header = [&](size_t at, uint16_t len, uint8_t type, uint32_t addrs, uint32_t flags) {
                put16(at, len); v[at + 2] = 5; v[at + 3] = type; put32(at + 4, addrs); put32(at + 8, flags); put16(at + 0xc, 1);
                put16(at + 0x10, static_cast<uint16_t>(kHdr)); put16(at + 0x12, 0x18);
                v[at + 0x18] = 6; v[at + 0x18 + 2] = 6; v[at + 0x18 + 3] = 14; v[at + 0x18 + 4] = 2; v[at + 0x18 + 7] = static_cast<uint8_t>(kData);
                put32(at + 0x18 + 8, 1500);
            };
            const size_t m1 = 0, l1 = kHdr + 56;
            v.resize(l1 + kHdr + 48);
            header(m1, static_cast<uint16_t>(l1), 0x0e, 0x10, 0x8843);          // RTM_IFINFO, RTA_IFP; UP BROADCAST RUNNING SIMPLEX MULTICAST
            uint8_t* dl = v.data() + kHdr;                                      // sockaddr_dl: "wl0" + a locally administered MAC
            dl[0] = 54; dl[1] = 18; dl[2] = 1; dl[4] = 6; dl[5] = 3; dl[6] = 6;
            std::memcpy(dl + 8, "wl0", 3);
            const uint8_t mac[6] = {0x02, 0x00, static_cast<uint8_t>(ip >> 24), static_cast<uint8_t>(ip >> 16), static_cast<uint8_t>(ip >> 8),
                                    static_cast<uint8_t>(ip)};
            std::memcpy(dl + 11, mac, 6);
            const size_t m2 = l1;
            header(m2, static_cast<uint16_t>(kHdr + 48), 0x0c, 0xa4, 0x8843);  // RTM_NEWADDR: RTA_NETMASK, RTA_IFA, RTA_BRD
            auto sin = [&](size_t at, uint32_t a) {
                v[at] = 16; v[at + 1] = 2;
                v[at + 4] = static_cast<uint8_t>(a >> 24); v[at + 5] = static_cast<uint8_t>(a >> 16);
                v[at + 6] = static_cast<uint8_t>(a >> 8); v[at + 7] = static_cast<uint8_t>(a);
            };
            sin(m2 + kHdr, mask); sin(m2 + kHdr + 16, ip); sin(m2 + kHdr + 32, brd);
            const ipc::GuestBuffer out = req.output(0);
            if (!out.addr || out.size == 0) {
                bsd_ret(rsp, {0, 0});
                rsp.put(static_cast<uint32_t>(v.size()));
                return 0;
            }
            if (out.size < v.size()) {
                bsd_ret(rsp, {-1, 12});   // ENOMEM: the caller asks the length again
                rsp.put(uint32_t{0});
                return 0;
            }
            buf_write(out, v.data(), v.size());
            bsd_ret(rsp, {0, 0});
            rsp.put(static_cast<uint32_t>(v.size()));
            return 0;
        });
        // SendMMsg (fd, vlen, flags) and RecvMMsg (fd, vlen, flags, reserved, timeval): one in/out buffer holding the messages in
        // nn::socket's serialized form (layout after Ryujinx Sockets/Bsd/Types/BsdMsgHdr.cs, MIT): one header byte, then per message
        // u32 name length + name, u32 iov count, per iov u64 length + data, u32 control length + control, u32 flags, u32 length
        // (the bytes moved, written back). The SDK's gRPC moves all its TCP data with these two. Host TCP sockets only.
        auto mmsg = [](bool send) {
            return [send](ipc::Incoming& req, ipc::Outgoing& rsp) -> uint32_t {
                const int fd = req.read<int32_t>(0), vlen = req.read<int32_t>(4), flags = req.read<int32_t>(8);
                if (!host::is_host_fd(fd)) return bsd_ret(rsp, {-1, kBsdNetDown});
                const ipc::GuestBuffer buf = req.output(0);
                uint8_t* p = buf_mut(buf);
                const uint8_t* end = p + buf.size;
                if (!buf.addr || buf.size < 1) return bsd_ret(rsp, {-1, vsock::kEinval});
                uint8_t* q = p + 1;
                auto rd32 = [&](uint32_t* v) { if (q + 4 > end) return false; std::memcpy(v, q, 4); q += 4; return true; };
                int done = 0;
                vsock::Ret last{0, 0};
                if (host::is_dgram(fd)) {
                    // Datagrams: each message is one datagram (its iovs gathered or scattered), the name is the peer's sockaddr.
                    std::vector<uint8_t> tmp;
                    for (int m = 0; m < vlen; ++m) {
                        uint32_t namelen = 0, iovs = 0, ctl = 0;
                        if (!rd32(&namelen) || q + namelen > end) return bsd_ret(rsp, {-1, 14});
                        uint8_t* name = q;
                        q += namelen;
                        if (!rd32(&iovs)) return bsd_ret(rsp, {-1, 14});
                        std::vector<std::pair<uint8_t*, uint64_t>> parts;
                        uint64_t total = 0;
                        for (uint32_t i = 0; i < iovs; ++i) {
                            uint64_t len = 0;
                            if (q + 8 > end) return bsd_ret(rsp, {-1, 14});
                            std::memcpy(&len, q, 8);
                            q += 8;
                            if (len > static_cast<uint64_t>(end - q)) return bsd_ret(rsp, {-1, 14});
                            parts.emplace_back(q, len);
                            total += len;
                            q += len;
                        }
                        if (!rd32(&ctl) || q + ctl > end) return bsd_ret(rsp, {-1, 14});
                        q += ctl;
                        if (q + 8 > end) return bsd_ret(rsp, {-1, 14});
                        tmp.resize(static_cast<size_t>(total ? total : 1));
                        vsock::Addr a{};
                        if (send) {
                            size_t o = 0;
                            for (auto& pr : parts) { std::memcpy(tmp.data() + o, pr.first, static_cast<size_t>(pr.second)); o += static_cast<size_t>(pr.second); }
                            const bool have = namelen >= 8 && name[1] == vsock::kAfInet;
                            if (have) {
                                a.port = static_cast<uint16_t>((name[2] << 8) | name[3]);
                                a.ip = (uint32_t{name[4]} << 24) | (uint32_t{name[5]} << 16) | (uint32_t{name[6]} << 8) | name[7];
                            }
                            last = host::sendto(fd, tmp.data(), static_cast<size_t>(total), flags, have ? &a : nullptr);
                        } else {
                            last = host::recvfrom(fd, tmp.data(), static_cast<size_t>(total), done ? (flags | vsock::kMsgDontwait) : flags, &a);
                            if (!last.err) {
                                size_t o = 0, left = static_cast<size_t>(last.ret);
                                for (auto& pr : parts) {
                                    const size_t c = left < pr.second ? left : static_cast<size_t>(pr.second);
                                    std::memcpy(pr.first, tmp.data() + o, c);
                                    o += c;
                                    left -= c;
                                }
                                if (namelen >= 8) {
                                    name[0] = 16; name[1] = static_cast<uint8_t>(vsock::kAfInet);
                                    name[2] = static_cast<uint8_t>(a.port >> 8); name[3] = static_cast<uint8_t>(a.port);
                                    name[4] = static_cast<uint8_t>(a.ip >> 24); name[5] = static_cast<uint8_t>(a.ip >> 16);
                                    name[6] = static_cast<uint8_t>(a.ip >> 8); name[7] = static_cast<uint8_t>(a.ip);
                                }
                            }
                        }
                        q += 4;                               // msg flags
                        if (last.err) break;
                        const uint32_t moved = static_cast<uint32_t>(last.ret);
                        std::memcpy(q, &moved, 4);            // msg length
                        q += 4;
                        ++done;
                    }
                    if (done == 0 && last.err) return bsd_ret(rsp, {-1, last.err});
                    return bsd_ret(rsp, {done, 0});
                }
                for (int m = 0; m < vlen; ++m) {
                    uint32_t namelen = 0, iovs = 0, ctl = 0;
                    if (!rd32(&namelen) || q + namelen > end) return bsd_ret(rsp, {-1, 14});
                    q += namelen;
                    if (!rd32(&iovs)) return bsd_ret(rsp, {-1, 14});
                    uint32_t moved = 0;
                    bool stop = false;
                    for (uint32_t i = 0; i < iovs; ++i) {
                        uint64_t len = 0;
                        if (q + 8 > end) return bsd_ret(rsp, {-1, 14});
                        std::memcpy(&len, q, 8);
                        q += 8;
                        if (len > static_cast<uint64_t>(end - q)) return bsd_ret(rsp, {-1, 14});
                        if (len && !stop) {
                            last = send ? host::send(fd, q, static_cast<size_t>(len), flags)
                                        : host::recv(fd, q, static_cast<size_t>(len), moved ? (flags | vsock::kMsgDontwait) : flags);
                            if (last.err || last.ret <= 0) stop = true;
                            else {
                                moved += static_cast<uint32_t>(last.ret);
                                if (static_cast<uint64_t>(last.ret) < len) stop = true;
                            }
                        }
                        q += len;
                    }
                    if (!rd32(&ctl) || q + ctl > end) return bsd_ret(rsp, {-1, 14});
                    q += ctl;
                    if (q + 8 > end) return bsd_ret(rsp, {-1, 14});
                    q += 4;                               // msg flags
                    std::memcpy(q, &moved, 4);            // msg length
                    q += 4;
                    const bool eof = !send && !last.err && last.ret == 0;
                    if (moved || eof) ++done;
                    if (stop && !(moved && !last.err)) break;
                    if (!send) break;                     // a stream: one message per call is all there is to read at once
                }
                if (done == 0 && last.err) return bsd_ret(rsp, {-1, last.err});
                return bsd_ret(rsp, {done, 0});
            };
        };
        cmd(s, "bsd", 29, "RecvMMsg", mmsg(false));
        cmd(s, "bsd", 30, "SendMMsg", mmsg(true));
    });
}

}  // namespace nxrt::services::netsvc
