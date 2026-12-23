// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
// See ldn_protocol.h.
#include "ldn_protocol.h"

#include <charconv>
#include <string_view>

#include "nxrt/config.h"
#include "nxrt/log.h"
#include "nxrt/text.h"
#include "../net/lobby.h"
#include "../net/net_policy.h"

namespace nxrt::services::ldn_impl {

namespace {

constexpr uint16_t kOldHostPort = 47600;    // where a host of an older version listened; a hosting game is on kRelayDefaultPort now
constexpr uint16_t kRelayPort = 47610;      // a relay program's port when the address names none
constexpr std::string_view kRetiredRelay = "204.216.111.91";   // the old project's public relay: written by its launcher, not typed by a player

struct Address {
    std::string ip;
    uint16_t port = 0;   // 0: none given
};

// "<IPv4>[:<port>]", an address a device can have. Host names are not taken.
bool parse_address(const std::string& s, Address* out) {
    const size_t colon = s.find(':');
    out->ip = s.substr(0, colon);
    out->port = 0;
    uint32_t v4 = 0;
    if (!net::parse_v4(out->ip.c_str(), &v4) || (v4 >> 24) == 0 || (v4 >> 24) >= 224) return false;
    if (colon == std::string::npos) return true;
    const char* const first = s.data() + colon + 1;
    const char* const last = s.data() + s.size();
    const auto r = std::from_chars(first, last, out->port);
    return r.ec == std::errc{} && r.ptr == last && out->port != 0;
}

std::string server_at(const Address& a, uint16_t port) { return a.ip + ":" + std::to_string(port); }

// The keys of an older version. Home network unless they name an internet game this version can play the same way.
ProtocolChoice carry_over(const std::string& mode, bool internet, const std::string& relay) {
    ProtocolChoice c;
    c.carried = true;
    const bool join = mode.rfind("join:", 0) == 0;
    if (!internet) {
        if (join) c.note = "[net] mode = " + mode + " is not used any more: hosts on the home network are found by themselves";
        return c;
    }
    const auto unusable = [&](const std::string& what) {
        c.note = what + " is not an address (<IPv4>[:<port>]): home network";
        c.warn = true;
        return c;
    };
    Address a;
    if (!relay.empty()) {   // a relay wins over a join: left from an earlier visit (#239)
        if (!parse_address(relay, &a)) return unusable("[net] relay = " + relay);
        if (a.ip == kRetiredRelay) {
            c.note = "[net] relay is the old project's public relay, which is not used any more: home network";
            return c;
        }
        c.server = server_at(a, a.port ? a.port : kRelayPort);
    } else if (join) {
        if (!parse_address(mode.substr(5), &a)) return unusable("[net] mode = " + mode);
        c.server = server_at(a, a.port == 0 || a.port == kOldHostPort ? vnet::kRelayDefaultPort : a.port);
    } else if (mode == "auto" || mode.rfind("auto:", 0) == 0) {
        c.server = "auto";
    } else {
        return unusable("[net] mode = " + mode);
    }
    c.protocol = Protocol::Linkplay;
    c.note = "settings of an older version: internet play with [net] server = " + c.server;
    return c;
}

}  // namespace

ProtocolChoice resolve_protocol(const ProtocolKeys& k) {
    const std::string p = text::lower_trim(k.protocol), mode = text::lower_trim(k.mode);
    ProtocolChoice c;
    if (mode.empty() || mode == "off" || mode == "0") {
        c.protocol = Protocol::Off;
    } else if (p.empty() || p == "native") {
        return carry_over(mode, k.internet, text::trim(k.relay));
    } else if (p == "linkplay") {
        c.protocol = Protocol::Linkplay;
    } else if (p != "lan") {
        c.note = "[net] protocol = " + p + " is not lan or linkplay: lan";
        c.warn = true;
    }
    return c;
}

Protocol protocol() {
    static const Protocol chosen = [] {
        ProtocolKeys k;
        k.protocol = config_get_str("net", "protocol", "");
        k.mode = config_get_str("net", "mode", "auto");
        k.internet = config_get_bool("net", "internet", false);
        k.relay = config_get_str("net", "relay", "");
        const ProtocolChoice c = resolve_protocol(k);
        if (!c.note.empty()) {
            if (c.warn) NXLOG_W("net", "ldn: %s", c.note.c_str());
            else NXLOG_I("net", "ldn: %s", c.note.c_str());
        }
        if (c.carried && c.protocol == Protocol::Linkplay) {   // these two had no effect in the older version: a left value must not count now
            config_set_cli("net", "server", c.server.c_str());
            config_set_cli("net", "room_code", "");
        }
        NXLOG_I("net", "ldn: Link Play: %s", c.protocol == Protocol::Off ? "off ([net] mode = off)"
                                              : c.protocol == Protocol::Lan ? "home network ([net] protocol = lan)" : "internet ([net] protocol = linkplay)");
        return c.protocol;
    }();
    return chosen;
}

}  // namespace nxrt::services::ldn_impl
