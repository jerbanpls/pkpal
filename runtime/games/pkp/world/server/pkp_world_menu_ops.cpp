// SPDX-License-Identifier: GPL-3.0-or-later
// World server: the menu operations a player sends as intents (pkp_world_menu_ops.h).
#include "world/server/pkp_world_menu_ops.h"

#include <cstring>
#include <map>

#include "core/pkp_guest.h"
#include "core/pkp_layout.h"
#include "nxrt/log.h"
#include "world/server/pkp_world_player_data.h"
#include "world/shared/pkp_world_bag.h"
#include "world/shared/pkp_world_container.h"
#include "world/shared/pkp_world_players.h"

namespace nxrt::games::pkp::world::server::menu_ops {
namespace {

using proto::kTag;
namespace L = layout;
constexpr uint64_t kSlot = 16, kSlotItem = 8, kSlotCount = 0xc;
constexpr uint64_t kScratchRoom = 0x10000;   // the call's data sits there, its stack below

using Totals = std::map<uint32_t, uint32_t>;   // item word (bits 0..30) -> count

void add(Totals& t, uint32_t item, uint32_t count) {
    if (!(item & 0x1fff) || !count) return;
    t[item & 0x7fffffff] += count;
}

std::string totals_diff(const Totals& a, const Totals& b) {
    std::string s;
    char t[64];
    Totals all = a;
    for (const auto& [k, v] : b) all.emplace(k, 0);
    for (const auto& [k, v] : all) {
        const auto ia = a.find(k), ib = b.find(k);
        const uint32_t x = ia == a.end() ? 0 : ia->second, y = ib == b.end() ? 0 : ib->second;
        if (x == y) continue;
        std::snprintf(t, sizeof t, "%s0x%x %u -> %u", s.empty() ? "" : ", ", k, x, y);
        s += t;
    }
    return s;
}

// The 16-byte slots of a commit vector at `data` in the scratch area, and the vector {data, length} at `vec`.
void put_vector(uint64_t vec, uint64_t data, const std::vector<proto::BagSlot>& slots) {
    std::memset(reinterpret_cast<void*>(data), 0, slots.size() * kSlot);
    for (size_t i = 0; i < slots.size(); ++i) {
        guest::wr<uint32_t>(data + i * kSlot + kSlotItem, slots[i].item);
        guest::wr<uint8_t>(data + i * kSlot + kSlotCount, slots[i].count);
    }
    guest::wr<uint64_t>(vec, data);
    guest::wr<uint64_t>(vec + 8, slots.size());
}

bool buy(::Ctx* c, uint64_t base, const proto::Intent& in, std::string* what, std::string* why) {
    const uint32_t entry = in.menu[1], count = in.menu[2], flag = in.menu[3];
    if (!entry || entry > 0x7ff || !count || count > 999) {
        *why = "a buy of entry " + std::to_string(entry) + " x" + std::to_string(count) + " is out of range";
        return false;
    }
    const uint64_t sp = guest::scratch(c, kScratchRoom);
    const uint64_t r = guest::call_n<4>(c, base + L::kShopBuy, {0, entry, count, flag}, sp);
    char t[160];
    std::snprintf(t, sizeof t, "the shop's buy of entry %u x%u (flag %u; the client's screen player %u) for the acting player: %s", entry, count, flag,
                  in.menu[0], (r & 1) ? "bought" : "the game did not buy");
    if (!(r & 1)) {
        *why = std::string(t) + " (money, stock or room)";
        return false;
    }
    *what = t;
    return true;
}

bool claim(::Ctx* c, uint64_t base, unsigned slot, const proto::Intent& in, std::string* what, std::string* why) {
    const uint32_t id = in.menu[0];
    if (!id || id > L::kChallengeMax) {
        *why = "challenge id " + std::to_string(id) + " is out of range";
        return false;
    }
    const uint64_t root = guest::deref(base + L::kSaveRoot), cm = guest::deref(base + L::kChallengeManager);
    if (!root || !cm) {
        *why = "no save root or challenge manager on the server";
        return false;
    }
    const uint64_t state_at = root + L::kSaveChallenges + uint64_t{id} * L::kChallengeSize;
    const uint8_t was = guest::rd<uint8_t>(state_at);
    if (player_data::claimed(slot, static_cast<uint16_t>(id))) {
        *why = "this player claimed challenge " + std::to_string(id) + " already (world state " + std::to_string(was) + ")";
        return false;
    }
    if (was < L::kChallengeDone) {
        *why = "challenge " + std::to_string(id) + " is not done (world state " + std::to_string(was) + ")";
        return false;
    }
    if (was == L::kChallengeClaimed) guest::wr<uint8_t>(state_at, L::kChallengeDone);   // claimed by another player: open for this one
    const uint64_t sp = guest::scratch(c, kScratchRoom);
    const uint64_t r = guest::call(c, base + L::kChallengeClaim, cm, id, 0, 0, 0, sp);
    const uint8_t now = guest::rd<uint8_t>(state_at);
    char t[200];
    std::snprintf(t, sizeof t, "the claim of challenge %u (world state %u%s) returned %llu, state now %u", id, was,
                  was == L::kChallengeClaimed ? ", claimed by another player: set to 3 for this player's claim" : "",
                  static_cast<unsigned long long>(r & 0xff), now);
    if (now != L::kChallengeClaimed) {
        if (was == L::kChallengeClaimed) guest::wr<uint8_t>(state_at, was);
        *why = std::string(t) + ": the game did not claim it";
        return false;
    }
    player_data::add_claim(slot, static_cast<uint16_t>(id));
    *what = t;
    return true;
}

bool container(::Ctx* c, uint64_t base, const proto::Intent& in, std::string* what, std::string* why) {
    const uint32_t kind = in.menu[0], type = in.menu[1], id = in.menu[2], bag_kind = in.menu[3];
    char t[256];
    if (kind == L::kCommitKindBag || kind == L::kCommitKindBag2 || static_cast<int8_t>(kind) == static_cast<int8_t>(L::kCommitKindNone)) {
        *why = "container kind " + std::to_string(kind) + " is not a container";
        return false;
    }
    if (in.bag.size() != proto::kBagSlots || in.slots.size() > container::kMaxSlots) {
        *why = "a container move with " + std::to_string(in.bag.size()) + " bag slots and " + std::to_string(in.slots.size()) + " container slots";
        return false;
    }
    container::Slice sl;
    if (!container::slice(c, base, kind, type, id, &sl)) {
        std::snprintf(t, sizeof t, "container (kind %u type %u id %u) has no slice on the server (store 0x%llx, first %u, count %u)", kind, type, id,
                      static_cast<unsigned long long>(sl.store), sl.first, sl.count);
        *why = t;
        return false;
    }
    const uint32_t first = sl.first, count = sl.count;
    const uint64_t store = sl.store;
    bag::Contents now_bag;
    bag::read(base, &now_bag);
    Totals before, after;
    for (const proto::BagSlot& s : now_bag.slots) add(before, s.item, s.count);
    for (const proto::BagSlot& s : container::read(sl)) add(before, s.item, s.count);
    for (const proto::BagSlot& s : in.bag) add(after, s.item, s.count);
    for (const proto::BagSlot& s : in.slots) add(after, s.item, s.count);
    if (before != after) {
        *why = "the move changes what the bag and the container hold together: " + totals_diff(before, after);
        return false;
    }
    const uint64_t sp = guest::scratch(c, kScratchRoom);
    const uint64_t vec = sp + 0x200, data = sp + 0x300;
    put_vector(vec, data, in.bag);
    const uint64_t rb = guest::call(c, base + L::kBagCommit, 0, bag_kind, vec, type, id, sp);
    put_vector(vec, data, in.slots);
    const uint64_t rc = guest::call(c, base + L::kContainerCommit, 0, kind, vec, type, id, sp);
    std::snprintf(t, sizeof t, "container move (kind %u type %u id %u: slice %u + %u at store 0x%llx; %zu slots sent): bag commit (kind %u) %llu, "
                  "container commit %llu",
                  kind, type, id, first, count, static_cast<unsigned long long>(store), in.slots.size(), bag_kind, static_cast<unsigned long long>(rb & 0xff),
                  static_cast<unsigned long long>(rc & 0xff));
    if (!(rc & 1)) {
        *why = std::string(t) + ": the game did not take it";
        return false;
    }
    *what = t;
    return true;
}

bool craft(::Ctx* c, uint64_t base, const proto::Intent& in, std::string* what, std::string* why) {
    const uint32_t recipe_id = in.menu[0], count = in.menu[1];
    if (!recipe_id || !count || count > 999u) {
        *why = "craft recipe " + std::to_string(recipe_id) + " x" + std::to_string(count) + " is out of range";
        return false;
    }
    const uint64_t sp = guest::scratch(c, kScratchRoom);
    // 0x74eae0 reads *(uint16_t*)(wb + 10) unconditionally; place zeroed dummy workbench ABOVE stack (sp+0x200) so 0x74df80's frame cannot collide.
    const uint64_t wb = sp + 0x200;
    std::memset(reinterpret_cast<void*>(wb), 0, 0x80);
    // Always consume materials on server (w3 = 1; never trust client's consume flag).
    const uint64_t r = guest::call_n<5>(c, base + L::kCraftExecute, {wb, recipe_id, count, 1, 0}, sp);
    char t[160];
    std::snprintf(t, sizeof t, "craft recipe %u x%u: returned %llu", recipe_id, count, static_cast<unsigned long long>(r & 0xff));
    if (!(r & 1)) {
        *why = std::string(t) + ": the game did not craft it";
        return false;
    }
    *what = t;
    return true;
}

bool stamp_exchange(::Ctx* c, uint64_t base, const proto::Intent&, std::string* what, std::string* why) {
    const uint64_t root = guest::deref(base + L::kSaveRoot), cm = guest::deref(base + L::kChallengeManager);
    if (!root || !cm) {
        *why = "no save root or challenge manager on server";
        return false;
    }
    const uint64_t sp = guest::scratch(c, kScratchRoom);
    const uint32_t total = static_cast<uint32_t>(guest::call_n<0>(c, base + L::kStampExchangeSum, {}, sp));
    if (total == 0) {
        *why = "stamp exchange total is 0";
        return false;
    }
    if (!guest::ok(root + L::kStampCurrent, L::kStampCurrentSize)) {
        *why = "stamp current area not readable on server";
        return false;
    }
    const uint32_t cur = static_cast<uint32_t>(guest::call_n<1>(c, base + L::kMoneyGet, {cm}, sp));
    guest::call_n<2>(c, base + L::kMoneySet, {cm, cur + total}, sp);
    // Consume the 5 current-stamp bytes at R+kStampCurrent so replaying StampExchange cannot pay twice.
    std::memset(reinterpret_cast<void*>(root + L::kStampCurrent), 0, L::kStampCurrentSize);
    char t[128];
    std::snprintf(t, sizeof t, "stamp exchange paid %u coins (%u -> %u) and cleared current stamps", total, cur, cur + total);
    *what = t;
    return true;
}

}  // namespace

uint8_t challenge_state(uint64_t base, uint32_t id) {
    const uint64_t root = guest::deref(base + L::kSaveRoot);
    return root && id && id <= L::kChallengeMax ? guest::rd<uint8_t>(root + L::kSaveChallenges + uint64_t{id} * L::kChallengeSize) : 0;
}

bool run(::Ctx* c, uint64_t base, unsigned slot, const proto::Intent& in, std::string* what, std::string* why) {
    switch (in.type) {
        case proto::IntentType::Buy: return buy(c, base, in, what, why);
        case proto::IntentType::Claim: return claim(c, base, slot, in, what, why);
        case proto::IntentType::Container: return container(c, base, in, what, why);
        case proto::IntentType::Craft: return craft(c, base, in, what, why);
        case proto::IntentType::StampExchange: return stamp_exchange(c, base, in, what, why);
        default: *why = "not a menu operation"; return false;
    }
}

void reset_check(uint64_t base) {
    if (!guest::deref(base + L::kSaveRoot) || !players::world_up(base)) return;   // before the world's save is in, the states read 0
    static bool logged = false;
    if (!logged) {   // once: what the world's challenges are at (the claimable ones by id)
        logged = true;
        std::string done;
        int n[5] = {};
        for (uint32_t id = 1; id <= L::kChallengeMax; ++id) {
            const uint8_t s = challenge_state(base, id);
            if (s <= 4) ++n[s];
            if (s == L::kChallengeDone && done.size() < 400) done += (done.empty() ? "" : ",") + std::to_string(id);
        }
        NXLOG_I(kTag, "menu ops: the world's challenges at the first check: %d unseen, %d / %d open, %d done (to claim: %s), %d claimed", n[0], n[1], n[2],
                n[3], done.empty() ? "none" : done.c_str(), n[4]);
    }
    for (uint16_t id : player_data::all_claims()) {
        const uint8_t s = challenge_state(base, id);
        if (s >= L::kChallengeDone) continue;
        const int n = player_data::clear_claim(id);
        NXLOG_I(kTag, "menu ops: challenge %u is open again in the world (state %u): dropped from %d players' claims", id, s, n);
    }
}

}  // namespace nxrt::games::pkp::world::server::menu_ops
