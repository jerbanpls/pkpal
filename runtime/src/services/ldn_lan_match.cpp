// SPDX-License-Identifier: GPL-3.0-or-later
// Matching lan Link Play networks for a scan, and describing them in the log (ldn_lan_match.h).
#include "ldn_lan_match.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <mutex>

#include "nxrt/game.h"
#include "nxrt/log.h"
#include "../net/net_policy.h"
#include "ldn_internal.h"

namespace nxrt::services::ldn_impl {

const char* mismatch(const ScanFilter& f, const NetworkInfo& ni) {
    if ((f.flag & kFilterLocalCommunicationId) && f.id.intent.local_comm_id != ni.id.intent.local_comm_id) return "other network id";
    if ((f.flag & kFilterSessionId) && std::memcmp(f.id.session_id, ni.id.session_id, sizeof f.id.session_id) != 0) return "other session";
    if ((f.flag & kFilterNetworkType) && !(f.network_type & ni.common.network_type))   // bits: 3 asks for every kind
         return "other network type";
    if ((f.flag & kFilterSsid) &&
        (f.ssid.length != ni.common.ssid.length || std::memcmp(f.ssid.raw, ni.common.ssid.raw, std::min<size_t>(f.ssid.length, 32)) != 0))
        return "other SSID";
    if ((f.flag & kFilterSceneId) && f.id.intent.scene_id != ni.id.intent.scene_id) return "other scene";
    return nullptr;
}

// The game's "default" local communication id (all ones). A console's ldn service takes slot 0 of the title's control data instead,
// which is the title's own program id (game::Info::program_id). Without this a host here advertised 0xffffffffffffffff and its scan
// filter asked for it, so consoles (which resolve it) and this build never listed each other's networks.
uint64_t resolve_default(uint64_t id) {
    if (id != ~0ull) return id;
    const uint64_t pid = game::info().program_id;
    static std::once_flag once;
    std::call_once(once, [pid] {
        if (pid)
            NXLOG_I("net", "ldn lan: the game's default network id 0xffffffffffffffff is 0x%016llx (the title's own id, as a console's ldn "
                    "takes it from the control data)", static_cast<unsigned long long>(pid));
        else
            NXLOG_W("net", "ldn lan: the game asks for its default network id and no program id is registered: other devices will not match");
    });
    return pid ? pid : id;
}

std::string describe(uint32_t ip, const NetworkInfo& ni) {
    char b[160];
    std::snprintf(b, sizeof b, "%s id 0x%016llx scene %u host \"%.32s\" %u/%u", net::format_v4(ip).c_str(),
                  static_cast<unsigned long long>(ni.id.intent.local_comm_id), ni.id.intent.scene_id, ni.ldn.nodes[0].user_name,
                  ni.ldn.node_count, ni.ldn.node_count_max);
    return b;
}

namespace {
constexpr uint8_t kMark[5] = {'P', 'K', 'P', 'L', 1};   // the last byte: the layout's version
constexpr size_t kVariantAt = sizeof kMark;

bool marked(const NodeInfo& n) { return std::memcmp(n.reserved_30, kMark, sizeof kMark) == 0; }
}  // namespace

void mark_node(NodeInfo* n) {
    std::memcpy(n->reserved_30, kMark, sizeof kMark);
    n->reserved_30[kVariantAt] = own_variant();
}

bool variant_differs(const NodeInfo& n, std::string* why) {
    if (!marked(n)) return false;
    std::string what;
    const uint8_t mine = own_variant(&what), theirs = n.reserved_30[kVariantAt];
    if (mine == theirs) return false;
    *why = (what.empty() ? "a gameplay setting" : what) + " differs (variant " + std::to_string(theirs) + " there, " + std::to_string(mine) +
           " here; 0 is off): every player of a session needs the same setting";
    return true;
}

std::string variant_unknown(const NodeInfo& n) {
    std::string what;
    if (marked(n) || own_variant(&what)) return {};
    return (what.empty() ? "a shared gameplay setting" : what) + " is off here, and this player's game does not say whether it is on there";
}

bool Quiet::due(const std::string& line) {
    const auto now = std::chrono::steady_clock::now();
    if (line == last && now - at < std::chrono::seconds(30)) {
        ++skipped;
        return false;
    }
    last = line;
    at = now;
    return true;
}

}  // namespace nxrt::services::ldn_impl
