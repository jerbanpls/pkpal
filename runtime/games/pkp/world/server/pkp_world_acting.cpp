// SPDX-License-Identifier: GPL-3.0-or-later
// World server: the acting scope (pkp_world_acting.h).
#include "world/server/pkp_world_acting.h"

#include <chrono>
#include <cstdio>
#include <cstring>
#include <set>
#include <utility>

#include "core/pkp_guest.h"
#include "core/pkp_layout.h"
#include "nxrt/log.h"
#include "world/proto/pkp_world_proto.h"
#include "world/server/pkp_world_player_data.h"
#include "world/shared/pkp_world_players.h"

namespace nxrt::games::pkp::world::server::acting {
namespace {

using proto::kTag;
namespace L = layout;
constexpr double kSwapLogIntervalS = 2.0;

int g_current_slot = -1;
int g_current_into = -1;
uint64_t g_server_own_body = 0;
uint64_t g_acting_body = 0;        // the acting body of the innermost open scope (0 outside any)
int g_last_log_slot = -1;
int g_last_log_into = -1;
double g_last_log_s = 0.0;
constexpr size_t kMaxLoggedCallers = 256;
std::set<std::pair<uint64_t, int>> g_is_local_callers;   // (caller, slot) whose first is-local answer in a scope was logged
unsigned g_is_local_unlogged = 0;

double now_s() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

uint64_t slot_ptr(uint64_t pm, unsigned slot) { return pm + L::kManagerPlayer + 8ull * slot; }

bool parse_uuid(const std::string& u, uint8_t out[L::kUserIdSize]) {
    if (u.size() != 2 * L::kUserIdSize) return false;
    for (size_t i = 0; i < L::kUserIdSize; ++i) {
        unsigned v = 0;
        if (std::sscanf(u.c_str() + 2 * i, "%2x", &v) != 1) return false;
        out[i] = static_cast<uint8_t>(v);
    }
    return true;
}

// H18: log-only midhook at 0x4dbcbc inside 0x4db9f4 ("Wanna move in here?") where w8 (creature leader actor id)
// is compared with w9 ([PM+0x30]+0x27fe). Proves lane-1 scopes expose the acting player's body at PM+0x30.
int on_move_in_leader_cmp(::Ctx* c, uint64_t, void*) {
    if (g_current_slot < 0) return 0;
    const uint16_t creature_leader = static_cast<uint16_t>(c->x[8] & 0xffff);
    const uint16_t pm0_actor = static_cast<uint16_t>(c->x[9] & 0xffff);
    NXLOG_I(kTag, "acting: move-in follower test 0x4dbcbc (slot %d, lane %d): creature_leader=0x%x vs [PM+0x30]+0x27fe=0x%x -> %s",
            g_current_slot, g_current_into, creature_leader, pm0_actor, creature_leader == pm0_actor ? "MATCH" : "MISMATCH");
    return 0;
}

// The game's own answer of 0x2e3d9c from the fields (layout kIsLocalPlayer).
bool fields_say_local(uint64_t a) {
    const uint32_t mode = guest::rd<uint32_t>(a + L::kPlayerMode);
    return mode == 0 || (mode == 1 && guest::rd<uint8_t>(a + L::kPlayerModeByte) == 1);
}

void log_is_local(::Ctx* c, uint64_t base, uint64_t a, bool answer, bool game) {
    const uint64_t caller = c->x[30] - base;
    if (g_is_local_callers.size() >= kMaxLoggedCallers) {
        ++g_is_local_unlogged;
        return;
    }
    if (!g_is_local_callers.insert({caller, g_current_slot}).second) return;
    NXLOG_I(kTag, "acting: is-local 0x2e3d9c from main+0x%llx (slot %d, lane %d): %s 0x%llx -> %d (the game's fields say %d; %u answers not logged)",
            static_cast<unsigned long long>(caller), g_current_slot, g_current_into, a == g_acting_body ? "acting body" : "server's own body",
            static_cast<unsigned long long>(a), answer ? 1 : 0, game ? 1 : 0, g_is_local_unlogged);
}

uint64_t g_hook_base = 0;

// #1267: offline, "this process's own player" (vt+0x200) is PM slot 0's body by its PM-slot field, which the PM swap does not change, so
// every own-player test failed for players 2-4 inside their scope (the talk's invite 0x657a20 -> 0x658fc0, the leave 0x659588 -> 0x658aa0,
// walk-over pickup 0x3fb9e0, tool eligibility 0x40a6e8, pull-back 0x4e794c and the rest of R2 group E). Inside a scope the acting body is
// the own player and the server's own body is not; outside a scope, and for every other body, the game answers.
int on_is_local(::Ctx* c, uint64_t, void*) {
    if (g_current_slot < 0 || !g_acting_body) return 0;
    const uint64_t a = c->x[0];
    if (a != g_acting_body && a != g_server_own_body) return 0;
    const bool answer = a == g_acting_body;
    log_is_local(c, g_hook_base, a, answer, fields_say_local(a));
    c->x[0] = answer ? 1 : 0;
    return 1;
}

// vt+0x1f8 (actor, w1 pad) calls vt+0x200; it keeps the fields' answer for the two bodies the scope changes, so the position and heading
// getters (pad 0: the save copy when local) and the pad-bound code see each body as the game set it up.
int on_is_local_pad(::Ctx* c, uint64_t, void*) {
    if (g_current_slot < 0 || !g_acting_body) return 0;
    const uint64_t a = c->x[0];
    if (a != g_acting_body && a != g_server_own_body) return 0;
    const uint8_t pad = guest::rd<uint8_t>(a + L::kPlayerModeByte);
    c->x[0] = pad == static_cast<uint8_t>(c->x[1] & 0xff) && fields_say_local(a) ? 1 : 0;
    return 1;
}

}  // namespace

void install(HookSet& hooks, uint64_t base) {
    g_hook_base = base;
    g_is_local_callers.clear();
    g_is_local_unlogged = 0;
    hooks.add_mid(base + L::kMoveInLeaderCmp, &on_move_in_leader_cmp);
    hooks.add_entry(base + L::kIsLocalPlayer, &on_is_local);
    hooks.add_entry(base + L::kIsLocalPad, &on_is_local_pad);
    NXLOG_I(kTag, "acting: identity swap active (49 B R+0x%llx + lane-1 PM[0] alias; 0x4dbcbc test hook installed); is-local 0x%llx answers "
                  "for the acting body inside a scope, local-pad 0x%llx keeps the fields' answer",
            static_cast<unsigned long long>(L::kOwnPlayerName), static_cast<unsigned long long>(L::kIsLocalPlayer),
            static_cast<unsigned long long>(L::kIsLocalPad));
}

void stop() {}

bool enter(uint64_t base, unsigned slot, const bag::Contents& player_bag, Scope* s, std::string* why, unsigned into) {
    *s = Scope{};
    s->slot = slot;
    s->into = into;
    const uint64_t pm = players::manager(base);
    s->own_body = players::in_slot(base, into);
    s->body = players::in_slot(base, slot);
    // An empty PM slot `into` (no player seated there; never slot 0, the server's own body) takes the body as it is: the swap leaves
    // the player's own slot empty for the scope.
    if (!pm || (!s->own_body && into == 0) || !s->body || into >= players::kSlots) {
        *why = !pm ? "no player manager" : !s->own_body ? "no body in PM slot " + std::to_string(into) : "no server body in the player's slot";
        return false;
    }
    if (!bag::read(base, &s->own_bag) || !bag::write(base, player_bag)) {
        *why = "the bag could not be swapped in";
        return false;
    }
    for (unsigned i = 0; i < players::kSlots; ++i) s->saved_pm[i] = players::in_slot(base, i);
    if (into == 0) {
        if (slot != 0) {
            guest::wr<uint64_t>(slot_ptr(pm, 0), s->body);
            guest::wr<uint64_t>(slot_ptr(pm, slot), s->saved_pm[0]);
            s->swapped = true;
        }
    } else {
        // H18: lane-1 (and any non-0 `into`) talks read both PM[into] (lane-aware code) and PM[0] (legacy single-player
        // tests such as 0x4db9f4 "Wanna move in here?" and 0x784800 passcode owner via 0x2816b0(0)). Put the acting body
        // in both PM[0] and PM[into], while keeping the server's own body (saved_pm[0]) in a free/vacated slot so
        // 0x281360(PM, &own_id) (used by H17 follower leave) still resolves it.
        std::array<uint64_t, players::kSlots> next = s->saved_pm;
        next[0] = s->body;
        next[into] = s->body;
        if (slot != 0 && slot != into) next[slot] = 0;
        auto place_displaced = [&](uint64_t ptr) {
            if (!ptr || ptr == s->body) return;
            for (unsigned i = 0; i < players::kSlots; ++i)
                if (next[i] == ptr) return;
            if (slot >= 2 && next[slot] == 0) {
                next[slot] = ptr;
                return;
            }
            for (unsigned i = 0; i < players::kSlots; ++i)
                if (i != 0 && i != into && next[i] == 0) {
                    next[i] = ptr;
                    return;
                }
        };
        place_displaced(s->saved_pm[0]);
        place_displaced(s->saved_pm[into]);
        for (unsigned i = 0; i < players::kSlots; ++i) guest::wr<uint64_t>(slot_ptr(pm, i), next[i]);
        s->swapped = true;
    }
    // H18 (PLAN 3.5): swap the 49 B identity block (R + 0x13d3a68: 33 B m_PlayerName + 16 B m_UserID at 0x13d3a89)
    // so 0x2cfc88 (offline arm) and every inline reader of R+0x13d3a89 see the acting player's UUID and name.
    const uint64_t r = guest::deref(base + L::kSaveRoot);
    const std::string u = player_data::uuid(slot);
    uint8_t uid[L::kUserIdSize]{};
    if (r && guest::ok(r + L::kOwnPlayerName, L::kOwnIdentityBytes) && parse_uuid(u, uid)) {
        std::memcpy(s->own_identity.data(), reinterpret_cast<const void*>(r + L::kOwnPlayerName), L::kOwnIdentityBytes);
        std::array<uint8_t, L::kOwnIdentityBytes> act{};
        // the join name only (who() is the log label "name uuid8 (slot N)", which NPCs then said); cut at a UTF-8 lead byte
        const std::string name = player_data::name(slot);
        size_t nlen = name.size() < L::kOwnPlayerNameSize - 1 ? name.size() : L::kOwnPlayerNameSize - 1;
        while (nlen < name.size() && nlen && (static_cast<uint8_t>(name[nlen]) & 0xc0) == 0x80) --nlen;
        if (nlen) std::memcpy(act.data(), name.data(), nlen);
        static int s_identity_logs = 0;
        if (++s_identity_logs <= 8)
            NXLOG_I(kTag, "acting: identity of slot %u in: name '%.*s' (%zu of %zu bytes), uuid %.8s", slot, static_cast<int>(nlen), name.data(), nlen,
                    name.size(), u.c_str());
        std::memcpy(act.data() + L::kOwnPlayerNameSize, uid, L::kUserIdSize);
        std::memcpy(reinterpret_cast<void*>(r + L::kOwnPlayerName), act.data(), L::kOwnIdentityBytes);
        s->identity_swapped = true;
    }
    friends::swap_in(base, slot, &s->friends);
    s->prev_slot = g_current_slot;
    s->prev_into = g_current_into;
    s->prev_own = g_server_own_body;
    s->prev_body = g_acting_body;
    g_current_slot = static_cast<int>(slot);
    g_current_into = static_cast<int>(into);
    g_acting_body = s->body;
    if (!g_server_own_body) g_server_own_body = s->saved_pm[0];
    s->ok = true;

    const double t = now_s();
    if (g_last_log_slot != static_cast<int>(slot) || g_last_log_into != static_cast<int>(into) || t - g_last_log_s >= kSwapLogIntervalS) {
        g_last_log_slot = static_cast<int>(slot);
        g_last_log_into = static_cast<int>(into);
        g_last_log_s = t;
        s->logged = true;
        NXLOG_I(kTag, "acting: swap IN  slot=%u lane=%u body=0x%llx (pm_swapped=%d pm0_aliased=%d id49_swapped=%d uuid=%s)",
                slot, into, static_cast<unsigned long long>(s->body), s->swapped ? 1 : 0, into != 0 ? 1 : 0, s->identity_swapped ? 1 : 0,
                u.empty() ? "-" : u.substr(0, 8).c_str());
    }
    return true;
}

void leave(uint64_t base, Scope& s, bag::Contents* after) {
    if (!s.ok) return;
    g_current_slot = s.prev_slot;
    g_current_into = s.prev_into;
    g_server_own_body = s.prev_own;
    g_acting_body = s.prev_body;
    friends::swap_out(base, s.friends);
    if (s.identity_swapped) {
        const uint64_t r = guest::deref(base + L::kSaveRoot);
        if (r && guest::ok(r + L::kOwnPlayerName, L::kOwnIdentityBytes))
            std::memcpy(reinterpret_cast<void*>(r + L::kOwnPlayerName), s.own_identity.data(), L::kOwnIdentityBytes);
    }
    bag::read(base, after);
    bag::write(base, s.own_bag);
    if (s.swapped) {
        const uint64_t pm = players::manager(base);
        for (unsigned i = 0; i < players::kSlots; ++i) guest::wr<uint64_t>(slot_ptr(pm, i), s.saved_pm[i]);
    }
    if (s.logged) {
        NXLOG_I(kTag, "acting: swap OUT slot=%u lane=%u (pm_restored=%d id49_restored=%d)",
                s.slot, s.into, s.swapped ? 1 : 0, s.identity_swapped ? 1 : 0);
    }
    s.ok = false;
}

int current_slot() { return g_current_slot; }
int current_into() { return g_current_into; }
uint64_t server_own_body(uint64_t base) { return g_server_own_body ? g_server_own_body : players::in_slot(base, 0); }
uint64_t acting_body() { return g_acting_body; }

}  // namespace nxrt::games::pkp::world::server::acting
