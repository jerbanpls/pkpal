// SPDX-License-Identifier: GPL-3.0-or-later
// The addresses lan Link Play ([net] protocol = lan) may connect or send to and take connections from: this PC or phone, a home network
// (RFC 1918), a link-local address, a tailnet (Tailscale's 100.64.0.0/10), and the local-network broadcast and multicast that discovery
// uses. No public address, so an answer from the network or guest code cannot lead that game elsewhere. Internet play through a relay
// (tcp.h, udp.h) and Cloud Islands go to the server the player typed and do not use this rule.
#pragma once

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>

namespace nxrt::net {

/// `ip` in host byte order.
inline bool dest_allowed(uint32_t ip) {
    const uint32_t a = ip >> 24;
    if (a == 127 || a == 10) return true;                          // loopback, 10/8
    if ((ip >> 20) == 0xAC1) return true;                         // 172.16/12
    if ((ip >> 16) == 0xC0A8) return true;                        // 192.168/16
    if ((ip >> 16) == 0xA9FE) return true;                        // 169.254/16
    if ((ip >> 22) == 0x191) return true;                         // 100.64/10 (the tailnet)
    if (ip == 0xFFFFFFFFu) return true;                           // limited broadcast (LAN discovery)
    if ((ip >> 8) == 0xE00000) return true;                       // 224.0.0.0/24 (link-local multicast: mDNS)
    return false;
}

/// A dotted IPv4 literal ("a.b.c.d") to host order; false for anything else (a host name is never resolved).
inline bool parse_v4(const char* s, uint32_t* out) {
    uint32_t v = 0;
    for (int i = 0; i < 4; ++i) {
        if (!*s || *s < '0' || *s > '9') return false;
        uint32_t n = 0;
        int digits = 0;
        while (*s >= '0' && *s <= '9') { n = n * 10 + static_cast<uint32_t>(*s - '0'); ++s; if (++digits > 3 || n > 255) return false; }
        v = (v << 8) | n;
        if (i < 3) { if (*s != '.') return false; ++s; }
    }
    if (*s) return false;
    *out = v;
    return true;
}

/// Host order to a dotted IPv4 literal (the reverse of parse_v4), for log lines and dialing.
inline std::string format_v4(uint32_t ip) {
    return std::to_string(ip >> 24) + "." + std::to_string((ip >> 16) & 255) + "." + std::to_string((ip >> 8) & 255) + "." + std::to_string(ip & 255);
}

}  // namespace nxrt::net
