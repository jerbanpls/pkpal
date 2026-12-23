// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
// Which Link Play this start uses ([net] protocol and mode): the only place that reads them, and the only place that understands the keys
// of older versions (protocol = native or absent, with internet, relay and mode = auto | join:<address>).
#pragma once
#include <cstdint>
#include <string>

namespace nxrt::services::ldn_impl {

enum class Protocol : uint8_t {
    Off,        // mode = off, whatever the protocol: local wireless answers as if nobody were near
    Lan,        // protocol = lan, the default: the home network (ldn_lan.cpp)
    Linkplay,   // protocol = linkplay: through a relay or the host's address (ldn_linkplay.cpp)
};

// The [net] values as they are set (file, player's file or environment).
struct ProtocolKeys {
    std::string protocol;        // empty: absent
    std::string mode = "auto";
    bool internet = false;
    std::string relay;
};

struct ProtocolChoice {
    Protocol protocol = Protocol::Lan;
    bool carried = false;        // read from an older version's keys: `server` replaces [net] server, and [net] room_code does not count
    std::string server;          // carried Linkplay only: "auto" or "<IPv4>:<port>"
    std::string note;            // what was changed or not understood, for the log; empty: nothing to say
    bool warn = false;           // the note is a warning
};

ProtocolChoice resolve_protocol(const ProtocolKeys& k);

// This start's choice: read, logged and (when carried) put in force once, on first use.
Protocol protocol();

}  // namespace nxrt::services::ldn_impl
