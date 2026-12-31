// SPDX-License-Identifier: GPL-3.0-or-later
// Host sockets: the game's AF_INET stream and datagram sockets as real host TCP and UDP sockets, used while Cloud Islands
// ([net] cloud_server) is on or a home network Link Play session ([net] protocol = lan) is started. Without Cloud Islands every destination goes through net_policy.h
// dest_allowed: this PC, the home network or a tailnet only. The Cloud Islands redirects are in network_cloud.cpp, not here.
#pragma once
#include <cstddef>
#include <cstdint>

#include "../net/vsock.h"

namespace nxrt::services::netsvc::host {

// Whether the sockets the game makes now are host sockets: Cloud Islands is on, or a lan Link Play session is started. Playing alone never
// gets one because of the Link Play setting. A socket stays what it was made as.
bool on();

struct PollFd {
    int32_t fd;
    int16_t events;
    int16_t revents;
};

// Host TCP sockets, descriptors from kFdBase (above vsock's 0..127, below the 1024-bit fd_set).
// Every call answers (ret, errno) with Linux errno numbers, as vsock does.
constexpr int kFdBase = 0x200;
bool is_host_fd(int fd);
bool any_host_fd(const PollFd* fds, size_t n);
vsock::Ret socket(int domain, int type, int protocol);
vsock::Ret eventfd(uint64_t init, int flags);          // bsd EventFd: flags bit 0 semaphore, bit 2 non-blocking; read/write are recv/send of 8 bytes
bool reconnect(int fd, vsock::Addr to);                 // swap the socket under fd for a new TCP connection to `to` (before any data)
int dup(int fd);                                        // a second descriptor of the same socket (-1: bad descriptor); for ssl
vsock::Ret connect(int fd, vsock::Addr a);
vsock::Ret bind(int fd, vsock::Addr a);
vsock::Ret send(int fd, const void* p, size_t n, int flags);
vsock::Ret recv(int fd, void* p, size_t n, int flags);
vsock::Ret sendto(int fd, const void* p, size_t n, int flags, const vsock::Addr* to);     // datagram sockets (host UDP): to may be null
vsock::Ret recvfrom(int fd, void* p, size_t n, int flags, vsock::Addr* from);            // from (may be null) gets the sender
bool is_dgram(int fd);
// This device's IPv4 address for peers, host order: on the way to the Cloud Islands server, else to the internet; 127.0.0.1 without a
// network. Looked up at most once a second, so it follows a change of network. Any thread.
uint32_t local_ip();
vsock::Ret shutdown(int fd, int how);
vsock::Ret close(int fd);
vsock::Ret fcntl(int fd, int cmd, int arg);
vsock::Ret setsockopt(int fd, int level, int opt, const void* v, size_t n);
vsock::Ret getsockopt(int fd, int level, int opt, void* v, size_t* n);
vsock::Ret getsockname(int fd, vsock::Addr* a);
vsock::Ret getpeername(int fd, vsock::Addr* a);
vsock::Ret poll(PollFd* fds, size_t n, int timeout_ms);                                    // non-host descriptors get revents 0
vsock::Ret select(int nfds, uint64_t* r, uint64_t* w, uint64_t* x, int timeout_ms);       // 1024-bit sets; non-host bits are cleared

// For the ssl passthrough: bytes waiting (-1: bad descriptor); one descriptor's readiness within timeout_ms (events and the answer are
// bit 0 read, bit 1 write, bit 2 except; 0 = timed out, -1 = bad descriptor); the pending SO_ERROR as a Linux errno (-1: bad descriptor).
int pending(int fd);
int wait_one(int fd, uint32_t events, int timeout_ms);
int so_error(int fd);

}  // namespace nxrt::services::netsvc::host
