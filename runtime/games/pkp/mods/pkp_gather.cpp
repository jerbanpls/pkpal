// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKP2NX contributors
// Gathering Boost: the count of a natural thing's item is multiplied just before the game gives it. The game's own code
// then fills the bag and puts on the ground what does not fit.
//
// How the game gives what a broken or picked thing holds:
//  * 0xa9b258 (x0 the drop manager, x1 a description whose first field points to an item slot) gives one slot: into the bag, or on
//    the ground through 0xaad060. The tools reach it from three places, each hooked at its call and at the instruction after it:
//     - 0x838928, the loop over a rolled drop set. Its function 0x8387e0 has many callers; the tool hits are the ones that return to
//       0x4778b8 (one cell) and 0x47af00 (an area). Its description (x19) holds "placed by the player" at + 0x38.
//     - 0x478598, the item a broken block or part turns back into. Its function 0x47851c has one caller, the tool hit (0x477958, where
//       Undo has a hook of its own, so the return address says nothing), with the hit in x25 and "placed by the player" in bit 0 of
//       its frame's + 0x6c. Hit mode 3 picks a thing up whole: left alone.
//     - 0x47afd0, the same for an area: the hit in x19, "placed by the player" in w21.
//    "Placed by the player" is the game's own answer (0xa9ab20: a flag saved with each block and part). A plant that grew counts as
//    natural there, so a harvest is boosted.
//  * 0x1bd808 picks a thing up by hand. A thing with the saved flag goes to 0x313290, a natural one to 0x313880 at 0x1bdacc: hooked.
//    The answer is "it all fit"; with "no" the thing stays in the world. With a boost, "at least the game's own one fit" is a yes.
//  * 0xaad060 puts a slot on the ground as `count` single drops. The world has 0x200 places for them, and a new drop takes the place
//    of the oldest one, which can be something the player dropped. So a boosted slot becomes one drop with the whole count (the
//    pickup 0xaac460 takes a count, and leaves on the ground what does not fit).
// Nothing else runs through these places: a drop on the ground, a box's contents and what the player drops have their own code.
// Only materials (kind 6) and food, crops and seeds (kind 7) are multiplied, and never an item the game keeps on its list of
// important drops (byte table 0x3740be4 by item id, read by 0x7d74b8).
#include "mods/pkp_gather.h"

#include "core/pkp_items.h"
#include "core/pkp_settings.h"
#include "nxrt/log.h"

namespace nxrt::games::pkp {
namespace {

using guest::rd;
using guest::wr;

constexpr const char* kTag = "pkp";
constexpr uint64_t kImportantDrops = M(0x3740be4);
constexpr uint64_t kSetGive = M(0x838928), kSetFromHit = M(0x4778b8), kSetFromArea = M(0x47af00);
constexpr uint64_t kBreakGive = M(0x478598);
constexpr uint64_t kAreaGive = M(0x47afd0);
constexpr uint64_t kHandAdd = M(0x1bdacc);
constexpr uint64_t kDropCount = M(0xaad178);   // strb w8, [sp, #0x34]: each drop's count (w8 = 1); w26 = the number of drops
constexpr uint64_t kReturnTo = 8;              // from x29: where the function goes back to
constexpr uint64_t kHitMode = 0x1a;
constexpr uint8_t kPickUpWhole = 3;
constexpr uint8_t kMaterial = 6, kFood = 7;
constexpr uint32_t kMostGiven = 10;            // the most one slot gets in the drop sets; 5 times that is still under a full stack

uint64_t g_base;
uint64_t g_giving;   // the boosted slot being given, from the call to the instruction after it, for hook_drop
uint64_t g_hand;     // the answer (its counts) of a boosted pick-up by hand, for the same time
uint32_t g_extra;    // and how much of that pick-up is extra
uint32_t g_lines;

// How many times as much this item gives now: 1 = leave it alone.
uint32_t boost(::Ctx* c, uint32_t id, uint32_t count) {
    const uint32_t times = settings::live_int(settings::Key::GatheringBoost);
    if (times <= 1 || !id || !count || count > kMostGiven || (guest::call(c, g_base + layout::kIsOnline, 0) & 1)) return 1;
    const uint64_t record = items::record(c, g_base, id);
    const uint8_t kind = record ? rd<uint8_t>(record + layout::kItemUseKind) : 0;
    if ((kind != kMaterial && kind != kFood) || rd<uint8_t>(g_base + kImportantDrops + id)) return 1;
    if (g_lines < 40) {
        ++g_lines;
        NXLOG_I(kTag, "gathering boost: item %u, %u -> %u", id, count, count * times);
    }
    return times;
}

// Before a call of 0xa9b258 for a natural thing: the slot gets the larger count.
int give(::Ctx* c) {
    const uint64_t slot = rd<uint64_t>(c->x[1]);
    const uint32_t count = rd<uint8_t>(slot + 0xc);
    const uint32_t times = boost(c, rd<uint32_t>(slot + items::kSlotPayload) & items::kIdMask, count);
    if (times == 1) return 0;
    wr<uint8_t>(slot + 0xc, static_cast<uint8_t>(count * times));
    g_giving = slot;
    return 0;
}
int hook_given(::Ctx*, uint64_t, void*) {
    g_giving = 0;
    return 0;
}

int hook_set(::Ctx* c, uint64_t, void*) {
    const uint64_t from = rd<uint64_t>(c->x[29] + kReturnTo) - g_base;
    return (from == kSetFromHit || from == kSetFromArea) && !rd<uint8_t>(c->x[19] + 0x38) ? give(c) : 0;
}

int hook_break(::Ctx* c, uint64_t, void*) {
    const uint64_t hit_frame = c->x[29] + 0x10;   // the caller's sp
    return !(rd<uint32_t>(hit_frame + 0x6c) & 1) && rd<uint8_t>(c->x[25] + kHitMode) != kPickUpWhole ? give(c) : 0;
}

int hook_area(::Ctx* c, uint64_t, void*) {
    return !static_cast<uint32_t>(c->x[21]) && rd<uint8_t>(c->x[19] + kHitMode) != kPickUpWhole ? give(c) : 0;
}

int hook_drop(::Ctx* c, uint64_t, void*) {
    const uint32_t count = static_cast<uint32_t>(c->x[26]);
    const uint64_t slot = g_giving;
    // The same item and count: the slot being given, not another drop.
    if (!slot || rd<uint8_t>(slot + 0xc) != count || ((rd<uint32_t>(slot + 8) ^ rd<uint32_t>(c->x[31] + 0x30)) & 0x7fffffff)) return 0;
    c->x[8] = count;
    c->x[26] = 1;
    return 0;
}

int hook_hand(::Ctx* c, uint64_t, void*) {
    const uint64_t item = c->x[1], result = c->x[2];
    const uint32_t count = rd<uint16_t>(item + 0xc);
    const uint32_t times = boost(c, rd<uint32_t>(item + 8) & items::kIdMask, count);
    if (times == 1) return 0;
    wr<uint16_t>(item + 0xc, static_cast<uint16_t>(count * times));
    g_hand = result, g_extra = count * (times - 1);
    return 0;
}
int hook_hand_done(::Ctx* c, uint64_t, void*) {
    if (g_hand) c->x[0] = rd<uint16_t>(g_hand + 8) <= g_extra;   // what did not fit is all extra
    g_hand = 0;
    return 0;
}

void install(const FeatureInstall& in) {
    g_base = in.base;
    in.hooks.add_mid(in.base + kSetGive, &hook_set);
    in.hooks.add_mid(in.base + kSetGive + 4, &hook_given);
    in.hooks.add_mid(in.base + kBreakGive, &hook_break);
    in.hooks.add_mid(in.base + kBreakGive + 4, &hook_given);
    in.hooks.add_mid(in.base + kAreaGive, &hook_area);
    in.hooks.add_mid(in.base + kAreaGive + 4, &hook_given);
    in.hooks.add_mid(in.base + kHandAdd, &hook_hand);
    in.hooks.add_mid(in.base + kHandAdd + 4, &hook_hand_done);
    in.hooks.add_mid(in.base + kDropCount, &hook_drop);
}

}  // namespace
const Feature kGatherFeature = {.name = "gathering_boost", .install = &install};

}  // namespace nxrt::games::pkp
