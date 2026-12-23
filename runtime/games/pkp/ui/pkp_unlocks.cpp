// SPDX-License-Identifier: GPL-3.0-or-later
// The unlock and complete buttons of the Cheats tab (pkp_unlocks.h). They write the player's save in memory, so each one works the same way:
//   * cheats::save() gives the save root or refuses (no save, Link Play, Cloud Island, another game version);
//   * the range it may write is checked as a whole first;
//   * the ids come from the game's own data tables, and a table that cannot be read refuses before anything is written. Tables are read
//     with tables::row, never with row_or_first: that one answers from the first table while the asked-for one is not held;
//   * what the game has a harmless function for goes through that function; the rest are the bits the game's own code sets, one byte or
//     u16 at a time, only where they are clear.
// A press runs inside the hook at the entry of the game's option store (pkp_options.cpp), on the game thread. guest::call puts the whole
// register context back after each call, and at a function's entry nothing of the game lies below the stack pointer, so calls run on the
// thread's own stack as they do elsewhere.
// The offsets and functions were read from the 3.0.0 code. Seen on a console (2026-12-20): recipes only, 1008 real ids, the empty ids left
// alone. The others were read from code, not run.
#include "ui/pkp_unlocks.h"

#include <algorithm>
#include <array>
#include <bitset>
#include <chrono>
#include <cstdint>
#include <iterator>

#include "core/pkp_guest.h"
#include "core/pkp_layout.h"
#include "core/pkp_tables.h"
#include "nxrt/log.h"
#include "nxrt/memory.h"
#include "ui/pkp_item_edit.h"

namespace nxrt::games::pkp::unlocks {
namespace {

using guest::ok;
using guest::rd;
using guest::wr;

constexpr const char* kTag = "pkp";
constexpr uint64_t kBase = mem::kMainBase;

// The record of a table's row (*(row + 8)) when its first `need` bytes are readable, else 0: the game has no such id.
uint64_t record_of(::Ctx* c, uint64_t table, uint32_t id, uint64_t need) {
    const uint64_t row = tables::row(c, kBase, table, id);
    const uint64_t rec = row ? guest::deref(row + 8) : 0;
    return rec && ok(rec, need) ? rec : 0;
}

bool bit0(uint64_t at) { return rd<uint8_t>(at) & 1; }

// Sets `bits` in the byte at `at` (its range checked by the caller); true when any was clear.
bool set_bits(uint64_t at, uint8_t bits) {
    const uint8_t b = rd<uint8_t>(at);
    if ((b & bits) == bits) return false;
    wr<uint8_t>(at, static_cast<uint8_t>(b | bits));
    return true;
}

Result refused(const char* what, const char* why) {
    NXLOG_W(kTag, "cheats: %s: refused, %s; nothing changed", what, why);
    return Result::Refused;
}

// The local player's character, which the game's learners write to; 0 while there is none.
uint64_t player() {
    const uint64_t pm = guest::deref(kBase + layout::kPlayerManager);
    const uint64_t p = pm ? guest::deref(pm + layout::kManagerPlayer) : 0;
    return p && ok(p, layout::kPlayerObjectSize) ? p : 0;
}

bool real_item(uint32_t id) { return id >= 1 && id <= layout::kItemIdMax; }

// A recipe is real when its record makes an item (about two thirds of the ids 1..kRecipeMax). An empty id is never learned.
bool real_recipe(::Ctx* c, uint32_t id) {
    const uint64_t rec = record_of(c, layout::kRecipeDataTable, id, layout::kRecipeDataItem + 2);
    return rec && real_item(rd<uint16_t>(rec + layout::kRecipeDataItem));
}

// A move is real when its record holds a message id the game's learn message takes.
bool real_move(::Ctx* c, uint32_t id) {
    const uint64_t rec = record_of(c, layout::kSkillDataTable, id, layout::kSkillDataMessage + 2);
    const uint16_t msg = rec ? rd<uint16_t>(rec + layout::kSkillDataMessage) : 0;
    return msg >= 1 && msg <= layout::kSkillDataMessageMax;
}

// The moves a player learns (the save editor's list). A move must be here and real in the table. Ids 20..24 are learned by game code too
// (0x60e328) but have their own Link Play handling (pkp_layout.h), so they stay out.
constexpr bool listed_move(uint32_t id) { return (id >= 1 && id <= 6) || (id >= 10 && id <= 13); }

// Function flags (save root + kSaveAbilities) no learner sets: what the save editor sets beside a move. Each is set once its move is
// learned and the flag it builds on is set, in this order.
struct MoveFlag {
    uint32_t move;    // 0: no move of the list to wait for
    uint32_t flag;
    uint32_t after;   // 0: builds on no flag
};
constexpr MoveFlag kMoveFlags[] = {
    {0, layout::kFlagJump, 0},
    {10, layout::kFlagSurf, 0},
    {10, layout::kFlagDive, layout::kFlagSurf},
    {10, layout::kFlagBoostSurf, layout::kFlagDive},
    {11, layout::kFlagGlide, 0},
    {1, layout::kFlagBoostLeafage, 0},
    {3, layout::kFlagLiquidAbsorption, 0},
    {3, layout::kFlagBoostWaterGun, 0},
    {4, layout::kFlagBoostRockSmash, 0},
    {4, layout::kFlagBoostRockSmashExtra, 0},
    {5, layout::kFlagBoostCut, 0},
};
static_assert(std::ranges::all_of(kMoveFlags, [](const MoveFlag& f) { return f.flag / 8 < layout::kAbilityBytes; }));

// The hidden items whose history bit 0 is itself a learned look or hairstyle (pkp_layout.h, m_itemHistory).
constexpr bool is_look(uint32_t id) {
    return id - layout::kLookItemFirst < layout::kLookItemCount || id - layout::kHairItemFirst < layout::kHairItemCount;
}

}  // namespace

// The records are set directly, not through the learner kRecipeLearn (the arguments after its id are not known): the next learn order and
// the known flag. The order is written first, so a known recipe always has one.
Result recipes(::Ctx* c) {
    constexpr const char* kWhat = "learn all recipes";
    const uint64_t save = cheats::save(c, kWhat);
    if (!save) return Result::Refused;
    const uint64_t recs = save + layout::kSaveRecipes;
    if (!ok(recs, (layout::kRecipeMax + 1) * layout::kRecipeSize)) return refused(kWhat, "the recipe list is not readable");
    if (!real_recipe(c, 1)) return refused(kWhat, "the game's recipe table is not readable");   // recipe 1 is real on 3.0.0

    uint32_t highest = 0;
    for (uint32_t id = 1; id <= layout::kRecipeMax; ++id) {
        const uint64_t r = recs + id * layout::kRecipeSize;
        if (rd<uint8_t>(r + layout::kRecipeFlags) & layout::kRecipeKnown) highest = std::max<uint32_t>(highest, rd<uint16_t>(r + 2));
    }
    if (highest + layout::kRecipeMax > 0xffff) return refused(kWhat, "the save's learn order has no room left");
    uint32_t order = highest, real = 0, empty = 0;
    for (uint32_t id = 1; id <= layout::kRecipeMax; ++id) {
        if (!real_recipe(c, id)) {
            ++empty;
            continue;
        }
        ++real;
        const uint64_t r = recs + id * layout::kRecipeSize;
        if (rd<uint8_t>(r + layout::kRecipeFlags) & layout::kRecipeKnown) continue;
        wr<uint16_t>(r + 2, static_cast<uint16_t>(++order));
        set_bits(r + layout::kRecipeFlags, layout::kRecipeKnown);
    }
    NXLOG_I(kTag, "cheats: %s: %u newly learned, highest learn order was %u; %u real recipes, %u empty ids left alone", kWhat, order - highest, highest,
            real, empty);
    return order != highest ? Result::Done : Result::Nothing;
}

// The history byte of an item, as the game's marker kItemHistoryMark sets it (its code):
//   bit 0 obtained: set on every call. The item list and the other readers test it with bit 4 (`& 0x11`, e.g. 0x4ef104, 0x314ca8).
//   bit 6 set as well when the player is on their own island and not a Link Play visitor; read alone by 0x316198, 0x6c6c18, 0x68b47c
//         (what for is not known).
//   bit 1 set only on the first obtain (bits 0 and 4 both clear before), with a "collect" play report.
//   bit 2 is not the marker's: 0x113aa60 sets it and the list's readers (0x113b374, 0xf4f0c0) take it clear as "new", so the items marked
//         here show as new until looked at, as after a real pickup.
// The marker is not called: it would queue a notice and a play report for thousands of items. kItemAcquireRecipes, which the game calls after
// it on a pickup, is not called either: this only fills the list. The looks and hairstyles are left out: their bit 0 is not "seen" but
// "learned", so marking them would hand them out.
Result items(::Ctx* c) {
    constexpr const char* kWhat = "complete item list";
    const uint64_t save = cheats::save(c, kWhat);
    if (!save) return Result::Refused;
    const uint64_t hist = save + layout::kItemHistory;
    if (!ok(hist, layout::kItemHistoryMax)) return refused(kWhat, "the item list is not readable");

    const auto t0 = std::chrono::steady_clock::now();
    static uint16_t ids[layout::kItemHistoryMax];   // the game thread only
    const size_t n = std::min<size_t>(item_edit::list_addable(c, ids, std::size(ids)), std::size(ids));   // one name lookup per id
    if (!n) return refused(kWhat, "no item has a record and a name (item table not readable)");
    uint32_t changed = 0, first = 0, looks = 0;
    for (size_t k = 0; k < n; ++k) {
        const uint32_t id = ids[k];
        if (!id || id >= layout::kItemHistoryMax) continue;
        if (is_look(id)) {
            ++looks;
            continue;
        }
        const bool is_first = !(rd<uint8_t>(hist + id) & 0x11);
        if (!set_bits(hist + id, is_first ? 0x43 : 0x41)) continue;
        ++changed;
        first += is_first;
    }
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
    NXLOG_I(kTag, "cheats: %s: %zu real items, %u changed (%u not obtained before), %u looks and hairstyles left alone; %lld ms", kWhat, n, changed, first,
            looks, static_cast<long long>(ms));
    return changed ? Result::Done : Result::Nothing;
}

// Each move goes through the game's learner kSkillLearn without its message (w2 0): it sets the learned bit and, for a wheel move, puts it on
// the wheel and hands it to the player. Then the function flags of kMoveFlags.
Result moves(::Ctx* c) {
    constexpr const char* kWhat = "learn all moves";
    const uint64_t save = cheats::save(c, kWhat);
    if (!save) return Result::Refused;
    const uint64_t hist = save + layout::kSaveSkillHistory, flags = save + layout::kSaveAbilities;
    if (!ok(hist, (layout::kSkillIdMax + 1) * layout::kSkillHistorySize) || !ok(flags, layout::kAbilityBytes))
        return refused(kWhat, "the move list is not readable");
    if (!player()) return refused(kWhat, "no player character");
    if (!real_move(c, 1)) return refused(kWhat, "the game's move table is not readable");   // move 1 is on the list

    const auto known = [&](uint32_t id) { return bit0(hist + id * layout::kSkillHistorySize + layout::kSkillHistoryLearned); };
    uint64_t learned = 0, unlisted = 0, missing = 0;   // bit id: learned now / real, not listed / listed, not real
    uint32_t failed = 0, flags_set = 0;
    static_assert(layout::kSkillIdMax < 64);
    for (uint32_t id = 1; id <= layout::kSkillIdMax; ++id) {
        const bool real = real_move(c, id), listed = listed_move(id);
        if (real != listed) (real ? unlisted : missing) |= 1ull << id;
        if (!real || !listed || known(id)) continue;
        guest::call(c, kBase + layout::kSkillLearn, save + layout::kSkillLearnThis, id, 0);
        if (known(id)) learned |= 1ull << id;
        else ++failed;
    }
    const auto has = [&](uint32_t flag) { return (rd<uint8_t>(flags + flag / 8) >> (flag & 7)) & 1; };
    for (const MoveFlag& f : kMoveFlags) {
        if ((f.move && !known(f.move)) || (f.after && !has(f.after))) continue;
        flags_set += set_bits(flags + f.flag / 8, static_cast<uint8_t>(1u << (f.flag & 7)));
    }
    NXLOG_I(kTag, "cheats: %s: newly learned (bit = id) 0x%llx, %u not taken by the learner, %u function flags set; left alone: real but not listed 0x%llx, "
                  "listed but not real 0x%llx", kWhat, static_cast<unsigned long long>(learned), failed, flags_set,
            static_cast<unsigned long long>(unlisted), static_cast<unsigned long long>(missing));
    return learned || flags_set ? Result::Done : Result::Nothing;
}

// Each emote an item gives goes through the game's learner kEmoteLearn with w3 1, as its reward giver passes it (no notice per emote).
Result emotes(::Ctx* c) {
    constexpr const char* kWhat = "learn all emotes";
    const uint64_t save = cheats::save(c, kWhat);
    if (!save) return Result::Refused;
    const uint64_t hist = save + layout::kSaveEmotes, me = player();
    if (!me) return refused(kWhat, "no player character");
    if (!ok(hist, layout::kEmoteIdMax + 1)) return refused(kWhat, "the emote list is not readable");

    std::bitset<layout::kEmoteIdMax + 1> real;
    for (uint32_t id = 1; id <= layout::kItemIdMax; ++id) {
        const uint64_t rec = record_of(c, layout::kItemTable, id, layout::kItemUseKind + 1);
        if (!rec || rd<uint8_t>(rec + layout::kItemUseKind) != layout::kItemUseEmote) continue;
        const uint8_t e = rd<uint8_t>(rec + layout::kItemUseArg);
        if (e >= 1 && e <= layout::kEmoteIdMax) real.set(e);
    }
    if (real.none()) return refused(kWhat, "no item gives an emote (item table not readable)");
    uint32_t learned = 0, failed = 0;
    for (uint32_t e = 1; e <= layout::kEmoteIdMax; ++e) {
        if (!real[e] || bit0(hist + e)) continue;
        guest::call(c, kBase + layout::kEmoteLearn, me, e, 0, 1);
        ++(bit0(hist + e) ? learned : failed);
    }
    NXLOG_I(kTag, "cheats: %s: %zu emotes, %u newly learned, %u not taken by the learner", kWhat, real.count(), learned, failed);
    return learned ? Result::Done : Result::Nothing;
}

// Bit 0 of every frame and filter the game's style list walks: ids 1..count - 1 of each. The counts are the game's fixed ones; there is no
// table row to test.
Result photo_styles(::Ctx* c) {
    constexpr const char* kWhat = "unlock photo styles";
    const uint64_t save = cheats::save(c, kWhat);
    if (!save) return Result::Refused;
    const uint64_t frames = save + layout::kSavePhotoFrames, filters = save + layout::kSavePhotoFilters;
    if (!ok(frames, layout::kPhotoFrameCount) || !ok(filters, layout::kPhotoFilterCount)) return refused(kWhat, "the style lists are not readable");
    uint32_t nf = 0, nl = 0;
    for (uint32_t i = 1; i < layout::kPhotoFrameCount; ++i) nf += set_bits(frames + i, 1);
    for (uint32_t i = 1; i < layout::kPhotoFilterCount; ++i) nl += set_bits(filters + i, 1);
    NXLOG_I(kTag, "cheats: %s: %u frames and %u filters unlocked", kWhat, nf, nl);
    return nf || nl ? Result::Done : Result::Nothing;
}

// Every real dex number seen and registered, every real habitat found and registered (bits 0 and 1), every real dish cooked (bit 0). Written
// directly: the game's calls would send a notice and a play report per entry. All three tables are read before the first write.
Result catalogue(::Ctx* c) {
    constexpr const char* kWhat = "complete catalogue";
    const uint64_t save = cheats::save(c, kWhat);
    if (!save) return Result::Refused;
    const uint64_t dex = save + layout::kSaveDex, hab = save + layout::kHabitatHistory, cook = save + layout::kSaveCooking;
    if (!ok(dex, layout::kDexMax + 1) || !ok(hab, (layout::kHabitatMax + 1) * layout::kHabitatHistorySize) || !ok(cook, layout::kCookingMax + 1))
        return refused(kWhat, "the catalogue is not readable");

    std::bitset<layout::kDexMax + 1> creatures;   // by dex number: several creature ids can share one
    std::bitset<layout::kHabitatMax + 1> habitats;
    std::bitset<layout::kCookingMax + 1> dishes;
    for (uint32_t id = 1; id <= layout::kCreatureMax; ++id) {
        const uint64_t rec = record_of(c, layout::kDexTable, id, layout::kDexNumber + 2);
        const uint16_t n = rec ? rd<uint16_t>(rec + layout::kDexNumber) : 0;
        if (n >= 1 && n <= layout::kDexMax) creatures.set(n);
    }
    for (uint32_t id = 1; id <= layout::kHabitatMax; ++id)
        if (record_of(c, layout::kHabitatTable, id, 1)) habitats.set(id);
    for (uint32_t id = 1; id <= layout::kCookingMax; ++id) {
        const uint64_t rec = record_of(c, layout::kCookingTable, id, 2);
        if (rec && real_item(rd<uint16_t>(rec))) dishes.set(id);
    }
    if (creatures.none() || habitats.none() || dishes.none()) {
        NXLOG_W(kTag, "cheats: %s: read %zu creatures, %zu habitats, %zu dishes", kWhat, creatures.count(), habitats.count(), dishes.count());
        return refused(kWhat, "a table of the game is not readable");
    }

    uint32_t nd = 0, nh = 0, nc = 0;
    for (uint32_t n = 1; n <= layout::kDexMax; ++n)
        if (creatures[n]) nd += set_bits(dex + n, 3);
    for (uint32_t id = 1; id <= layout::kHabitatMax; ++id)
        if (habitats[id]) nh += set_bits(hab + id * layout::kHabitatHistorySize, 3);
    for (uint32_t id = 1; id <= layout::kCookingMax; ++id)
        if (dishes[id]) nc += set_bits(cook + id, 1);
    NXLOG_I(kTag, "cheats: %s: changed %u of %zu creatures, %u of %zu habitats, %u of %zu dishes", kWhat, nd, creatures.count(), nh, habitats.count(), nc,
            dishes.count());
    return nd || nh || nc ? Result::Done : Result::Nothing;
}

// Only the creatures loaded nearby, through the game's own setter kFriendSet, so its level-up steps happen as the game does them. Each live
// resident slot gives its friendship component (kFriendComp); the setter is asked for the highest s16 and clamps it to the creature's own
// maximum. It refuses a creature the player has not met by itself; the same test on the record is made here first, to count them. Flag 0,
// as the game's own absolute caller passes it.
Result friendship(::Ctx* c) {
    constexpr const char* kWhat = "max friendship nearby";
    if (!layout::kFriendSet || !layout::kFriendComp) return refused(kWhat, "this game version has no known friendship setter");
    using UserId = std::array<uint8_t, layout::kUserIdSize>;
    const uint64_t save = cheats::save(c, kWhat);
    if (!save) return Result::Refused;
    const uint64_t pm = guest::deref(kBase + layout::kPlayerManager), recs = save + layout::kFriendOwn;
    const uint64_t sp = guest::scratch(c, 0x100), id_at = sp + 0x10;   // kFriendComp's &id argument
    UserId own{};
    if (!pm || !ok(pm + layout::kManagerKind2, layout::kManagerKind2Count * 8) || !ok(recs, layout::kFriendCount * layout::kFriendSize) ||
        !guest::read(save + layout::kOwnUserId, own) || !ok(sp, 0x100))
        return refused(kWhat, "the friendships are not readable");
    if (own == UserId{}) return refused(kWhat, "the save's own user id is empty");   // every creature no one has met would look met

    const auto met = [&](uint32_t chara) { return rd<UserId>(recs + chara * layout::kFriendSize + layout::kFriendUserId) == own; };
    std::bitset<layout::kFriendCount> reached;   // the met creatures with a live component
    uint32_t live = 0, raised = 0, same = 0, lowered = 0, not_met = 0;
    for (uint32_t slot = 0; slot < layout::kManagerKind2Count; ++slot) {
        if (!rd<uint64_t>(pm + layout::kManagerKind2 + slot * 8)) continue;
        wr<uint16_t>(id_at, static_cast<uint16_t>(layout::kResidentIdKind | slot));
        const uint64_t comp = guest::call(c, kBase + layout::kFriendComp, id_at, 0, 0, 0, 0, sp);
        if (!comp || comp == kBase + layout::kNoComponent || !ok(comp, layout::kFriendCompChara + 4)) continue;
        const uint32_t chara = rd<uint32_t>(comp + layout::kFriendCompChara);
        if (chara >= layout::kFriendCount) continue;
        ++live;
        if (!met(chara)) {
            ++not_met;
            continue;
        }
        reached.set(chara);
        const uint64_t points = recs + chara * layout::kFriendSize + layout::kFriendPoints;
        const int16_t before = rd<int16_t>(points);
        guest::call(c, kBase + layout::kFriendSet, comp, 0x7fff, 0, 0, 0, sp);
        const int16_t after = rd<int16_t>(points);
        if (after > before) ++raised;
        else if (after == before) ++same;   // at its maximum already, or one of the setter's own checks said no
        else {
            ++lowered;                      // it was above its maximum: the setter clamps
            NXLOG_W(kTag, "cheats: %s: creature %u went down, %d -> %d", kWhat, chara, before, after);
        }
    }
    uint32_t away = 0;
    for (uint32_t chara = 0; chara < layout::kFriendCount; ++chara) away += !reached[chara] && met(chara);
    NXLOG_I(kTag, "cheats: %s: %u loaded creatures: %u raised, %u unchanged (at the maximum or refused by the game), %u lowered, %u not met; %u met "
                  "creatures not nearby", kWhat, live, raised, same, lowered, not_met, away);
    return raised || lowered ? Result::Done : Result::Nothing;
}

}  // namespace nxrt::games::pkp::unlocks
