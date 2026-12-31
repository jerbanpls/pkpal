// SPDX-License-Identifier: GPL-3.0-or-later
// The host sockets lan Link Play (services/ldn_lan.cpp) needs besides tcp.h: one UDP socket on a fixed port that may broadcast, and
// a TCP listener. Winsock-style like udp.h and tcp.h. Every send goes through net_policy.h dest_allowed and the listener refuses a peer
// that is not this PC, the home network or the tailnet. A connection accept() hands out is a tcp::Handle (tcp.h send_all, recv_all,
// shutdown, close work on it).
#pragma once
#include <cstddef>
#include <cstdint>
#include <string>

#include "tcp.h"

namespace nxrt::lan_sock {

using Handle = uintptr_t;
constexpr Handle kBad = ~Handle{0};

// UDP on 0.0.0.0:port, broadcast allowed, address reuse on; recv waits at most recv_timeout_ms. kBad with a reason in *err.
Handle udp_open(uint16_t port, int recv_timeout_ms, std::string* err);
// One datagram to ip:port (host order). false: refused (not your network) or not sent.
bool udp_send(Handle h, uint32_t ip, uint16_t port, const void* p, size_t n);
// One datagram: its size (cut to cap), 0 when none came in time, -1 when the socket failed. *ip, *port: the sender (host order).
int udp_recv(Handle h, void* p, size_t cap, uint32_t* ip, uint16_t* port);
void udp_close(Handle h);

// This device's own address on the way to `to` (host order), 0 when there is none. It asks the route; nothing is sent.
uint32_t route_address(uint32_t to);
constexpr uint32_t kInternet = 0xC0000201u;   // 192.0.2.1 (TEST-NET-1, nobody's address) takes the way to the internet

// This device's address on its home network, for lan Link Play: an up, non-loopback IPv4 address on a home network (10/8, 172.16/12,
// 192.168/16, 169.254/16) whose netmask leaves room for other devices (/29 or wider: a phone's mobile-data link is a /30 or /32 point to
// point link, a tailnet address a /32), of the best kind of adapter there is (relay_server.h AdapterKind: a network card before a virtual
// adapter or a VPN), and there the one on the way to the internet.
// *bcast: that network's broadcast address. *seen: every address looked at and what it is, then the one taken, for the log.
// false when none qualifies.
bool home_address(uint32_t* ip, uint32_t* bcast, std::string* seen);

// TCP listener on 0.0.0.0:port. kBad with a reason in *err.
Handle tcp_listen(uint16_t port, std::string* err);
// The next connection within timeout_ms (TCP_NODELAY, the send timeout set), its peer in *peer_ip; tcp::kBad on timeout or failure.
// A peer outside dest_allowed is closed at once and counts as a timeout.
tcp::Handle tcp_accept(Handle listener, int timeout_ms, int send_timeout_ms, uint32_t* peer_ip);
void tcp_listen_close(Handle h);

}  // namespace nxrt::lan_sock
