// SPDX-License-Identifier: GPL-3.0-or-later
// World server mode: the game's player manager (pkp_world_players.h).
#include "world/shared/pkp_world_players.h"

#include <cstring>

#include "core/pkp_guest.h"
#include "core/pkp_layout.h"
#include "nxrt/log.h"
#include "world/proto/pkp_world_proto.h"
#include "world/shared/pkp_world_trip.h"

namespace nxrt::games::pkp::world::players {
namespace {

using proto::kTag;
namespace L = layout;

bool live(uint64_t ch) { return guest::ok(ch, L::kPlayerObjectSize) && guest::ok(guest::rd<uint64_t>(ch), L::kPlayerVfLocal + 8); }

void warp(::Ctx* c, uint64_t base, uint64_t ch, const float* pos) {
    const uint64_t sp = guest::scratch(c);
    guest::wr<uint64_t>(sp, 0);   // the stack argument (u8 0)
    std::memcpy(reinterpret_cast<void*>(sp + 0x10), pos, 16);
    guest::call_n<8>(c, base + L::kWarpPlayer, {ch, sp + 0x10, 0, 1, 1, 1, 0, 0}, sp);
}

bool local(::Ctx* c, uint64_t ch) { return (guest::call(c, guest::rd<uint64_t>(guest::rd<uint64_t>(ch) + L::kPlayerVfLocal), ch) & 1) != 0; }

}  // namespace

uint64_t manager(uint64_t base) {
    const uint64_t m = guest::deref(base + L::kPlayerManager);
    return guest::ok(m, L::kManagerIdCount + 4) && guest::ok(guest::deref(m + L::kManagerPool), 0x100) ? m : 0;
}

uint64_t in_slot(uint64_t base, unsigned pm_slot) {
    const uint64_t m = manager(base);
    if (!m || pm_slot >= kSlots) return 0;
    const uint64_t ch = guest::deref(m + L::kManagerPlayer + 8 * pm_slot);
    return live(ch) ? ch : 0;
}

bool world_up(uint64_t base) {
    const uint64_t m = manager(base);
    if (!m || !in_slot(base, 0)) return false;
    for (uint64_t i = 0; i < L::kManagerKind2Count; ++i)
        if (guest::deref(m + L::kManagerKind2 + 8 * i)) return true;
    // An area with no residents (P7 run s1: stage 12, creature census 0/64) has an empty kind-2 table for good: up once its loader
    // has finished the entry.
    const uint32_t ld = trip::loader_state();
    return ld != 0xffffffffu && ld >= L::kLoaderSettled;
}

bool position(uint64_t player, float out[4]) {
    if (!live(player)) return false;
    std::memcpy(out, reinterpret_cast<const void*>(player + L::kPosition), 16);
    return true;
}

unsigned member_index(uint64_t player) { return live(player) ? guest::rd<uint8_t>(player + L::kPlayerMemberIndex) : 0xffu; }

uint64_t spawn_remote(::Ctx* c, uint64_t base, unsigned pm_slot, unsigned member, const float at[4], const std::vector<uint8_t>& lk) {
    const uint64_t m = manager(base);
    if (!m || pm_slot == 0 || pm_slot >= kSlots) return 0;
    const uint64_t ch = guest::call(c, base + L::kSpawnPlayer, m, pm_slot, member, 0, 0);
    if (!live(ch)) {
        NXLOG_W(kTag, "players: the game made no player in PM slot %u (member %u): 0x%llx", pm_slot, member, static_cast<unsigned long long>(ch));
        return 0;
    }
    const uint16_t init = guest::rd<uint16_t>(ch + L::kPlayerInitMode);
    guest::wr<uint16_t>(ch + L::kPlayerInitMode, 0);   // 0x91 for a player made once the stage is up: never drawn (G0.1-RUNTIME)
    const bool own = local(c, ch);
    bool given = false;
    if (!own) {
        given = lk.size() == L::kLookBytes && set_look(c, base, ch, lk);
        if (!given) {   // no look for this player (yet): the game's random one (G0.1-RUNTIME 3)
            guest::call(c, base + L::kLookLoad, ch + L::kPlayerLook, 1);
            guest::call(c, base + L::kLookApply, ch + L::kPlayerLook);
        }
    }
    warp(c, base, ch, at);
    float p[4] = {};
    position(ch, p);
    NXLOG_I(kTag, "players: PM slot %u made for member %u: 0x%llx id 0x%x, init mode 0x%x -> 0, %s, at %.1f %.1f %.1f; id count %d", pm_slot, member,
            static_cast<unsigned long long>(ch), guest::rd<uint16_t>(ch + L::kPlayerActorId), init,
            own ? "LOCAL (unexpected; no look built)" : given ? "the player's own look" : "random look",
            p[0], p[1], p[2], guest::rd<int32_t>(m + L::kManagerIdCount));
    return ch;
}

void set_transform(::Ctx* c, uint64_t base, uint64_t player, const float pos[3], float heading) {
    if (!live(player)) return;
    const uint64_t sp = guest::scratch(c);
    std::memcpy(reinterpret_cast<void*>(sp + 0x10), pos, 12);
    guest::wr<float>(sp + 0x1c, 1.f);
    guest::call(c, base + L::kPlayerSetPosition, player, sp + 0x10, 1, 0, 0, sp);
    guest::call_nf<1, 1>(c, guest::rd<uint64_t>(guest::rd<uint64_t>(player) + L::kActorSetHeading), {player}, {heading}, nullptr, sp);
}

void warp_to(::Ctx* c, uint64_t base, uint64_t player, const float pos[3]) {
    if (!live(player)) return;
    const float p[4] = {pos[0], pos[1], pos[2], 1.f};
    warp(c, base, player, p);
}

void set_heading(::Ctx* c, uint64_t player, float heading) {
    if (!live(player)) return;
    guest::call_nf<1, 1>(c, guest::rd<uint64_t>(guest::rd<uint64_t>(player) + L::kActorSetHeading), {player}, {heading}, nullptr, guest::scratch(c));
}

void set_step(::Ctx* c, uint64_t base, uint64_t player, const float step[3]) {
    if (!live(player) || !guest::ok(guest::rd<uint64_t>(player + L::kPlayerBody), L::kBodyFlags + 2)) return;
    const uint64_t sp = guest::scratch(c);
    std::memcpy(reinterpret_cast<void*>(sp + 0x10), step, 12);
    guest::wr<float>(sp + 0x1c, 0.f);
    guest::call(c, base + L::kSetMovementStep, player, sp + 0x10, 0, 0, 0, sp);
}

bool airborne(uint64_t player) {
    if (!live(player)) return false;
    const uint64_t body = guest::rd<uint64_t>(player + L::kPlayerBody);
    return guest::ok(body, L::kBodyFlags + 2) && (guest::rd<uint16_t>(body + L::kBodyFlags) & L::kBodyAirborne) != 0;
}

std::vector<uint8_t> look(uint64_t base, uint64_t player) {
    const uint64_t r = guest::deref(base + L::kSaveRoot);
    if (!live(player) || !guest::ok(r, L::kLookRecords + kSlots * L::kLookRecordSize)) return {};
    const uint32_t idx = guest::rd<uint32_t>(player + L::kPlayerLook + L::kLookIndex);
    if (idx >= kSlots) return {};
    const uint8_t* p = reinterpret_cast<const uint8_t*>(r + L::kLookRecords + idx * L::kLookRecordSize + L::kLookPayload);
    return std::vector<uint8_t>(p, p + L::kLookBytes);
}

bool set_look(::Ctx* c, uint64_t base, uint64_t player, const std::vector<uint8_t>& lk) {
    const uint64_t r = guest::deref(base + L::kSaveRoot);
    if (!live(player) || lk.size() != L::kLookBytes || !guest::ok(r, L::kLookRecords + kSlots * L::kLookRecordSize)) return false;
    const uint32_t idx = guest::rd<uint32_t>(player + L::kPlayerLook + L::kLookIndex);
    if (idx >= kSlots) {
        NXLOG_W(kTag, "players: look of 0x%llx not set: its record index is %u", static_cast<unsigned long long>(player), idx);
        return false;
    }
    std::memcpy(reinterpret_cast<void*>(r + L::kLookRecords + idx * L::kLookRecordSize + L::kLookPayload), lk.data(), lk.size());
    guest::call(c, base + L::kLookLoad, player + L::kPlayerLook, 0);
    guest::call(c, base + L::kLookApply, player + L::kPlayerLook);
    return true;
}

void remove(::Ctx* c, uint64_t base, unsigned pm_slot) {
    const uint64_t m = manager(base);
    if (!m || pm_slot == 0 || pm_slot >= kSlots) return;
    const uint64_t ch = in_slot(base, pm_slot);
    if (!ch) {
        NXLOG_I(kTag, "players: PM slot %u is empty already (nothing to remove)", pm_slot);
        return;
    }
    const uint16_t id = guest::rd<uint16_t>(ch + L::kPlayerActorId);
    guest::call(c, base + L::kDeletePlayer, m, pm_slot);
    NXLOG_I(kTag, "players: PM slot %u (id 0x%x) removed; slot now 0x%llx, id count %d", pm_slot, id,
            static_cast<unsigned long long>(guest::deref(m + L::kManagerPlayer + 8 * pm_slot)), guest::rd<int32_t>(m + L::kManagerIdCount));
}

bool remake_own(::Ctx* c, uint64_t base, unsigned member) {
    const uint64_t m = manager(base);
    const uint64_t old = in_slot(base, 0);
    if (!m || !old) {
        NXLOG_W(kTag, "players: no own player to give member index %u", member);
        return false;
    }
    float p[4] = {};
    position(old, p);
    const unsigned was = member_index(old);
    guest::call(c, base + L::kDeletePlayer, m, 0);
    const uint64_t ch = guest::call(c, base + L::kSpawnPlayer, m, 0, member, 1, 0);
    if (!live(ch)) {
        NXLOG_E(kTag, "players: own player deleted (member %u) but the game made none with member %u: 0x%llx", was, member,
                static_cast<unsigned long long>(ch));
        return false;
    }
    warp(c, base, ch, p);
    float q[4] = {};
    position(ch, q);
    NXLOG_I(kTag, "players: own player (PM slot 0) member %u -> %u: 0x%llx id 0x%x, local %d, init mode 0x%x, back at %.1f %.1f %.1f", was, member,
            static_cast<unsigned long long>(ch), guest::rd<uint16_t>(ch + L::kPlayerActorId), local(c, ch) ? 1 : 0, guest::rd<uint16_t>(ch + L::kPlayerInitMode),
            q[0], q[1], q[2]);
    return true;
}

}  // namespace nxrt::games::pkp::world::players
