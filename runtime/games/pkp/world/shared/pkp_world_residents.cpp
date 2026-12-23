// SPDX-License-Identifier: GPL-3.0-or-later
// World server mode: residents through the game's own spawn and removal (pkp_world_residents.h).
#include "world/shared/pkp_world_residents.h"

#include <cstdio>
#include <cstring>

#include "core/pkp_guest.h"
#include "core/pkp_layout.h"
#include "world/shared/pkp_world_players.h"

namespace nxrt::games::pkp::world::residents {
namespace {

namespace L = layout;
constexpr uint64_t kActorIdKindMask = 0xf000, kActorIdKind2 = 0x2000;

// The stage data the spawn reads (CharacterStatus and AIState): **(main + kCharaStatusRoot), as 0x2c2e80 reads it.
uint64_t stage_data(uint64_t base) {
    const uint64_t s = guest::deref(guest::deref(base + L::kCharaStatusRoot));
    return guest::ok(s, L::kAiState + L::kAiStateSize * L::kCharaCount) && guest::ok(s, L::kCharaStatus + L::kCharaStatusStride * L::kCharaCount)
               ? s
               : 0;
}

uint64_t chara_manager(uint64_t base) {
    const uint64_t cm = guest::deref(guest::deref(base + L::kCharaManagerRoot));
    return guest::ok(cm, 0x100) ? cm + L::kCharaManagerOffset : 0;
}

bool is_resident(uint64_t base, uint64_t a) {
    return guest::ok(a, L::kResidentChara + 4) && guest::rd<uint64_t>(a) == base + L::kResidentVtable &&
           (guest::rd<uint16_t>(a + L::kPlayerActorId) & kActorIdKindMask) == kActorIdKind2;
}

}  // namespace

std::vector<uint8_t> record(uint64_t base, uint32_t chara) {
    const uint64_t s = stage_data(base);
    if (!s || chara >= L::kCharaCount) return {};
    std::vector<uint8_t> r(kRecordBytes);
    std::memcpy(r.data(), reinterpret_cast<const void*>(s + L::kCharaStatus + chara * L::kCharaStatusStride), L::kCharaStatusStride);
    const uint64_t ai = s + L::kAiState + chara * L::kAiStateSize;
    r[0x30] = guest::rd<uint8_t>(ai + L::kAiStateKind);
    r[0x31] = guest::rd<uint8_t>(ai + L::kAiStateRoster);
    return r;
}

uint64_t actor_of(uint64_t base, uint32_t chara) {
    const uint64_t m = players::manager(base);
    if (!m) return 0;
    for (uint64_t i = 0; i < L::kManagerKind2Count; ++i) {
        const uint64_t a = guest::deref(m + L::kManagerKind2 + 8 * i);
        if (is_resident(base, a) && guest::rd<uint32_t>(a + L::kResidentChara) == chara) return a;
    }
    return 0;
}

uint64_t actor_by_id(uint64_t base, uint16_t id) {
    const uint64_t m = players::manager(base);
    if (!m || (id & kActorIdKindMask) != kActorIdKind2) return 0;
    for (uint64_t i = 0; i < L::kManagerKind2Count; ++i) {
        const uint64_t a = guest::deref(m + L::kManagerKind2 + 8 * i);
        if (is_resident(base, a) && guest::rd<uint16_t>(a + L::kPlayerActorId) == id) return a;
    }
    return 0;
}

uint32_t chara_of(uint64_t base, uint64_t actor) {
    return is_resident(base, actor) ? guest::rd<uint32_t>(actor + L::kResidentChara) : L::kCharaCount;
}

uint64_t spawn(::Ctx* c, uint64_t base, uint32_t chara, const std::vector<uint8_t>& rec, std::string* why) {
    const uint64_t s = stage_data(base), cm = chara_manager(base);
    if (!s || !cm) {
        *why = "the stage data or the character manager is not there";
        return 0;
    }
    if (chara < L::kSpawnCharaBias || chara >= L::kCharaCount || rec.size() != kRecordBytes) {
        *why = "chara " + std::to_string(chara) + " or a record of " + std::to_string(rec.size()) + " bytes";
        return 0;
    }
    if (const uint64_t a = actor_of(base, chara)) return a;
    std::memcpy(reinterpret_cast<void*>(s + L::kCharaStatus + chara * L::kCharaStatusStride), rec.data(), L::kCharaStatusStride);
    const uint64_t ai = s + L::kAiState + chara * L::kAiStateSize;
    guest::wr<uint8_t>(ai + L::kAiStateKind, rec[0x30]);
    guest::wr<uint8_t>(ai + L::kAiStateRoster, rec[0x31]);
    if (!rec[0x30]) {
        *why = "the server's record has AIState kind 0 (the game refuses that spawn)";
        return 0;
    }
    const uint64_t a = guest::call_n<8>(c, base + L::kSpawnResident, {cm, chara - L::kSpawnCharaBias, 0, 1, L::kSpawnResidentMode, 0, 0, 0});
    if (!is_resident(base, a)) {
        char t[128];
        std::snprintf(t, sizeof t, "the game's spawn made none (returned 0x%llx; its population cap or another check)",
                      static_cast<unsigned long long>(a));
        *why = t;
        return 0;
    }
    return a;
}

bool remove(::Ctx* c, uint64_t base, uint64_t actor, std::string* why) {
    const uint64_t cm = chara_manager(base);
    if (!cm || !is_resident(base, actor)) {
        *why = cm ? "not a resident actor" : "no character manager";
        return false;
    }
    guest::call(c, base + L::kRemoveResident, cm, actor, 1, 0);
    return true;
}

}  // namespace nxrt::games::pkp::world::residents
