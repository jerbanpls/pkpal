// SPDX-License-Identifier: GPL-3.0-or-later
// World server: passcode boxes belong to the player who placed them (pkp_world_passcode.h).
#include "world/server/pkp_world_passcode.h"

#include <array>
#include <cstdio>
#include <cstring>
#include <string>

#include "core/pkp_guest.h"
#include "core/pkp_layout.h"
#include "nxrt/log.h"
#include "world/proto/pkp_world_proto.h"
#include "world/server/pkp_world_acting.h"
#include "world/server/pkp_world_player_data.h"
#include "world/shared/pkp_world_players.h"

namespace nxrt::games::pkp::world::server::passcode {
namespace {

using proto::kTag;
namespace L = layout;
using Id = std::array<uint8_t, L::kUserIdSize>;

uint64_t g_base = 0;
unsigned g_frames = 0;
std::array<std::string, L::kPasscodeBoxCount> g_seen;   // each record as last logged

std::string hex(const uint8_t* p, size_t n) {
    std::string s;
    char b[3];
    for (size_t i = 0; i < n; ++i) {
        std::snprintf(b, sizeof b, "%02x", p[i]);
        s += b;
    }
    return s;
}

bool id_of_uuid(const std::string& u, Id* out) {
    if (u.size() != 2 * L::kUserIdSize) return false;
    for (size_t i = 0; i < L::kUserIdSize; ++i) {
        unsigned v = 0;
        if (std::sscanf(u.c_str() + 2 * i, "%2x", &v) != 1) return false;
        (*out)[i] = static_cast<uint8_t>(v);
    }
    return true;
}

// The getter 0x2cfc88(x0 player, x8 &16-byte out [ARM64 sret]), for its two passcode callers only: the id of the
// player it is asked about. A player's actor id names its member index (0x1000 | slot + 1). Inside an acting scope
// (H18), PM+0x30 is already aliased to the acting player's body and R+0x13d3a89 holds its UUID; we still return the
// seated player's UUID explicitly and log scope/lane/caller.
int on_user_id(::Ctx* c, uint64_t, void*) {
    const uint64_t ret = c->x[30] - g_base;
    const char* what = ret == L::kPasscodeRegisterRet ? "placement" : ret == L::kPasscodeOwnerRet ? "owner test" : nullptr;
    if (!what) return 0;
    const uint64_t player = c->x[0];
    const uint64_t out_ptr = c->x[8];
    const int scope = acting::current_slot();
    const int lane = acting::current_into();
    const uint16_t id = player && guest::ok(player + L::kPlayerActorId, 2) ? guest::rd<uint16_t>(player + L::kPlayerActorId) : 0;
    const unsigned slot = (id >> 12) == 1 && !(id & 0x800) ? (id & 0xff) - 1u : ~0u;
    if (slot >= players::kSlots) {
        NXLOG_I(kTag, "passcode: %s asks user id of actor 0x%x (scope=%d lane=%d): the game's answer (invalid actor)", what, id, scope, lane);
        return 0;
    }
    const std::string u = player_data::uuid(slot);
    Id out{};
    if (!id_of_uuid(u, &out) || !guest::ok(out_ptr, out.size())) {
        NXLOG_I(kTag, "passcode: %s asks user id of slot %u (actor 0x%x, scope=%d lane=%d): no seated UUID (\"%s\"): the game's answer",
                what, slot, id, scope, lane, u.c_str());
        return 0;
    }
    std::memcpy(reinterpret_cast<void*>(out_ptr), out.data(), out.size());
    NXLOG_I(kTag, "passcode: %s asks user id of %s (slot %u, actor 0x%x, scope=%d lane=%d): UUID %s",
            what, player_data::who(slot).c_str(), slot, id, scope, lane, u.c_str());
    return 1;
}

std::string owner_name(const uint8_t* p) {
    const std::string h = hex(p, L::kUserIdSize);
    for (unsigned s = 0; s < players::kSlots; ++s)
        if (player_data::uuid(s) == h) return player_data::who(s);
    const uint64_t r = guest::deref(g_base + L::kSaveRoot);
    if (r && std::memcmp(p, reinterpret_cast<const void*>(r + L::kOwnUserId), L::kUserIdSize) == 0) return "the server's own id";
    return h.substr(0, 8) + " (not seated)";
}

void scan() {
    const uint64_t r = guest::deref(g_base + L::kSaveRoot);
    if (!r) return;
    for (unsigned i = 0; i < L::kPasscodeBoxCount; ++i) {
        const uint64_t e = r + L::kPasscodeBoxes + i * L::kPasscodeBoxSize;
        const bool used = guest::rd<uint8_t>(e + 0xe) & 1;
        const uint32_t xy = guest::rd<uint32_t>(e + 8);
        const uint8_t* owner = reinterpret_cast<const uint8_t*>(e + L::kPasscodeOwner);
        char line[160];
        if (used)
            std::snprintf(line, sizeof line, "at %u %u %u, owner %s, passcode %s", xy & 0xffff, xy >> 16, guest::rd<uint16_t>(e + 0xc),
                          hex(owner, L::kUserIdSize).c_str(), guest::rd<uint32_t>(e + 0x18) ? "set" : "none");
        const std::string now = used ? line : "";
        if (now == g_seen[i]) continue;
        if (used) NXLOG_I(kTag, "passcode: box record %u %s: %s (%s)", i, g_seen[i].empty() ? "new" : "changed", line, owner_name(owner).c_str());
        else NXLOG_I(kTag, "passcode: box record %u freed (was %s)", i, g_seen[i].c_str());
        g_seen[i] = now;
    }
}

}  // namespace

void install(HookSet& hooks, uint64_t base) {
    g_base = base;
    g_frames = 0;
    g_seen = {};
    hooks.add_entry(base + L::kUserIdOf, &on_user_id);
    NXLOG_I(kTag, "passcode: up (a box's owner is the UUID of the player who placed it; the records compared every %u frames)", kScanFrames);
}

void stop() { g_base = 0; }

void game_frame(::Ctx* c, bool stage_up) {
    (void)c;
    if (!g_base || !stage_up || ++g_frames % kScanFrames) return;
    scan();
}

}  // namespace nxrt::games::pkp::world::server::passcode
