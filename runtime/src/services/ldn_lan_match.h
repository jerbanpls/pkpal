// SPDX-License-Identifier: GPL-3.0-or-later
// Which lan Link Play networks a scan lists, and how they read in the log (ldn_lan.cpp): the game's scan filter, its default network id,
// a network's one-line description, the quieting of lines that repeat on every scan, and the session variant in a node's entry.
#pragma once

#include <chrono>
#include <cstdint>
#include <string>

#include "ldn_types.h"

namespace nxrt::services::ldn_impl {

// Why a scan answer does not pass the game's filter, or nullptr when it does.
const char* mismatch(const ScanFilter& f, const NetworkInfo& ni);

// The game's "default" local communication id (all ones) as a console's ldn takes it: the title's own program id.
uint64_t resolve_default(uint64_t id);

// "192.168.1.20 id 0x0400a3a01ee4c000 scene 0 host "name" 1/4"
std::string describe(uint32_t ip, const NetworkInfo& ni);

// The session variant (services_api.h ldnapi: a gameplay setting every player must share) travels in NodeInfo::reserved2, 16 bytes the
// format carries along and consoles and Ryujinx do not read. The bytes also say that the node is one of ours: a node without them has no
// such setting and is never refused for it.
void mark_node(NodeInfo* n);                                 // writes this device's variant into its own entry
bool variant_differs(const NodeInfo& n, std::string* why);   // n is one of ours with another variant; why: a sentence for the log

// For the log, empty when there is nothing to say: n is not one of ours and our own setting is off, so the two may play by different rules.
std::string variant_unknown(const NodeInfo& n);

// A line that would repeat on every scan (the game scans about once a second while its visit list is open): due when it changes,
// else at most every 30 s; skipped counts the lines left out since the last one logged.
struct Quiet {
    std::string last;
    std::chrono::steady_clock::time_point at{};
    unsigned skipped = 0;
    bool due(const std::string& line);
};

}  // namespace nxrt::services::ldn_impl
