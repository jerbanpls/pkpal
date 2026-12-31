// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKP2NX contributors
// Bigger Stacks: a slot holds up to 255 of an item, the most its count byte can say.
//
// The game has one limit for all items: the u16 at the start of row 0 of its table 0xe4 (99). All its code reads that u16 with one of
// the 14 instructions in kReads, each `ldrh w, [x8]`, and none uses x8 as that pointer again. The hook points x8 at 255 instead.
//
// The game relies on "no count is above the limit": it writes min(count, limit) whenever it stores a bag or a box (0xf651e0, 0xf653e0,
// 0x61b8e0, 0x250738), and a merge into a larger stack loses the rest (0x61c4d4). So the high limit stays for as long as the save holds
// one stack above 99, whatever the switch says, in Link Play and in Vanilla Mode too, and none of them is cut. Without the switch such
// stacks are split into free slots of the same bag or box; once none is left, the limit is the game's own again
// (also for a large stack that another player brings in after that: the row's text warns of it).
#include "mods/pkp_big_stacks.h"

#include <atomic>

#include "core/pkp_items.h"
#include "core/pkp_settings.h"
#include "mods/pkp_cheaters_chest.h"
#include "mods/pkp_portal_pod.h"
#include "nxrt/log.h"

namespace nxrt::games::pkp {
namespace {

using guest::rd;
using guest::wr;

constexpr const char* kTag = "pkp";
constexpr uint64_t kReads[] = {M(0x2d1c0c), M(0x2d1e7c), M(0x319608), M(0x31a00c), M(0x31a20c), M(0x31cf68), M(0x505040),
                               M(0x61a810), M(0x61bbc8), M(0x61bf40), M(0x61c174), M(0x61c7fc), M(0x61d8ec), M(0x61d9c4)};
constexpr uint16_t kNormal = 99, kBig = 255;
constexpr uint64_t kStatePermissions = 0xac;   // game state: 0 while no world is loaded, as pkp_cheats.cpp
constexpr uint64_t kSharedStore = 0x1402e40;   // save root: the slots of the boxes that are the same in every town (0x61a9c4)
constexpr uint32_t kSharedSlots = 0x5e5, kStageSlots = 0x7ae9;   // the bounds 0x31d438 checks
constexpr uint64_t kCarried = 0x7d28d8 + 0x780 + 0x80;   // save root: the 15 slots of each resident, 0x1e0 bytes a resident (0x2d1b80: item + 0x88, count + 0x8c)
constexpr uint32_t kPerFrame = 2048, kLoaderQuiet = 30;

// Where the save root has slots.
struct Place {
    uint64_t at;
    uint32_t records, stride, slots;
};
enum : uint32_t { kOwnBag, kVisitBag, kShared, kStage, kResidents, kPlaces };
constexpr Place kPlace[kPlaces] = {{layout::kSaveCommon + layout::kBagOffline, 1, 0, layout::kBagWholeSlots},
                                   {layout::kSaveCommon + layout::kBagOnline, 1, 0, layout::kBagWholeSlots},
                                   {kSharedStore, 1, 0, kSharedSlots},
                                   {layout::kStageContainerStore, 1, 0, kStageSlots},
                                   {kCarried, 0x416, 0x1e0, 15}};
constexpr uint32_t kAllSlots = 2 * layout::kBagWholeSlots + kSharedSlots + kStageSlots + 0x416 * 15;

uint64_t g_base;
bool g_vanilla;                   // read once at start, as pkp_mods.cpp
std::atomic<bool> g_high{true};   // the limit is 255; until the first look at a loaded town too
uint32_t g_world;                 // the stage, the session, and the switch of the last frame; 0: no world
uint32_t g_place, g_slot;         // the look's next slot
uint32_t g_left;                  // stacks above 99 this look found and could not split
uint32_t g_said;                  // g_left of the last log line
bool g_none;                      // a look within one frame found no such stack: none can come before the world or the switch changes
bool g_stuck;                     // no way to tell when a town has loaded: the limit stays 255
uint32_t g_tick, g_loader_seen, g_loader_state = layout::kLoaderSettled;   // the town loader's last step (kLoaderStep), as pkp_rescue.cpp

int hook_loader(::Ctx* c, uint64_t, void*) {
    g_loader_seen = g_tick;
    g_loader_state = rd<uint32_t>(c->x[0] + layout::kStepState);
    return 0;
}

// The stage changes before its boxes are read from the save file, so a look before the end of the load sees none of their stacks.
bool town_loads(uint64_t state) {
    return rd<uint32_t>(state + layout::kTripRecord) < layout::kStageRecordReady ||
           (g_loader_state < layout::kLoaderSettled && g_tick - g_loader_seen < kLoaderQuiet);
}

int hook_limit(::Ctx* c, uint64_t, void*) {
    if (g_high.load(std::memory_order_relaxed) && rd<uint16_t>(c->x[8]) == kNormal) c->x[8] = reinterpret_cast<uint64_t>(&kBig);
    return 0;
}

// The free slots a stack in this slot may be split into: the bag, or its own storage box, big storage box, or Portal Pod,
// or what our own mods keep in the shared store, whose items stay there with those mods off.
struct Room {
    uint64_t first;
    uint32_t slots;
};
Room room_of(::Ctx* c, uint64_t root, uint32_t place, uint32_t slot) {
    const uint64_t at = root + kPlace[place].at;
    if (place == kOwnBag) return {at, items::bag_open_slots(c, g_base)};
    for (const uint32_t type : {1u, 2u, 0x1bu}) {
        if (place != (type == 0x1b ? kShared : kStage)) continue;
        const uint32_t size = rd<uint16_t>(g_base + layout::kContainerSlotCounts + 2 * type);
        const uint32_t first = rd<uint16_t>(g_base + layout::kContainerSlotBases + 2 * type);
        const uint32_t boxes = type == 0x1b ? 1 : rd<uint16_t>(g_base + layout::kCabinetCounts + 2 * type);   // every pod is one box
        if (size && slot >= first && slot - first < boxes * size) return {at + (first + (slot - first) / size * size) * items::kSlotSize, size};
    }
    if (place == kShared)
        for (const Room own : {Room{kChestFirst, kChestSlots}, Room{kPodMoreFirst, kPodMoreSlots}})
            if (slot >= own.first && slot - own.first < own.slots) return {at + own.first * items::kSlotSize, own.slots};
    return {};
}

void split(uint64_t slot, Room room) {
    const uint32_t word = rd<uint32_t>(slot + 8), before = rd<uint8_t>(slot + 0xc);
    uint32_t count = before;
    for (uint32_t i = 0; i < room.slots && count > kNormal; ++i) {
        const uint64_t to = room.first + i * items::kSlotSize;
        const uint32_t old = rd<uint32_t>(to + 8);
        if (old & items::kIdMask) continue;
        const uint32_t part = std::min<uint32_t>(count - kNormal, kNormal);
        wr<uint32_t>(to + 8, (old & 0x80000000) | (word & 0x7fffffff));
        wr<uint8_t>(to + 0xc, static_cast<uint8_t>(part));
        count -= part;
        wr<uint8_t>(slot + 0xc, static_cast<uint8_t>(count));
    }
    if (count != before) NXLOG_I(kTag, "bigger stacks: item %u, a stack of %u split, %u stay in its slot", word & items::kIdMask, before, count);
}

// Looks at the next `n` slots; at the end of a whole look the limit follows what is left. A stack can move past a look of many frames,
// so only a look within one frame can say that there is none.
void look(::Ctx* c, uint64_t root, uint32_t n, bool may_split) {
    bool at_once = n >= kAllSlots;
    while (n) {
        const Place& p = kPlace[g_place];
        const uint32_t record = g_slot / p.slots, first = g_slot % p.slots, some = std::min(n, p.slots - first);
        const uint64_t at = root + p.at + record * p.stride + first * items::kSlotSize;
        if (!guest::ok(at, some * items::kSlotSize)) return;   // the limit stays as it is
        for (uint32_t i = 0; i < some; ++i) {
            const uint64_t slot = at + i * items::kSlotSize;
            if (rd<uint8_t>(slot + 0xc) <= kNormal || !(rd<uint32_t>(slot + 8) & items::kIdMask)) continue;
            g_high = true;
            if (may_split) split(slot, room_of(c, root, g_place, first + i));
            g_left += rd<uint8_t>(slot + 0xc) > kNormal;
        }
        n -= some;
        g_slot += some;
        if (g_slot < p.records * p.slots) continue;
        g_slot = 0;
        if (++g_place < kPlaces) continue;
        g_place = 0;
        if (!g_left && !at_once) {
            at_once = true;
            n = kAllSlots;
            continue;
        }
        g_none = !g_left;
        g_high = !g_none;
        if (g_left != g_said) NXLOG_I(kTag, "bigger stacks: %u stack(s) above 99 left, the limit is %u", g_left, g_left ? kBig : kNormal);
        g_said = g_left;
        g_left = 0;
    }
}

void game_frame(::Ctx* c) {
    ++g_tick;
    const uint64_t state = guest::deref(g_base + layout::kGameState), root = guest::deref(g_base + layout::kSaveRoot);
    uint32_t permissions = 0;
    uint8_t stage = 0, session = 1;
    if (g_stuck || !root || !state || !guest::read(state + kStatePermissions, permissions) || !permissions ||
        !guest::read(state + layout::kStateStage, stage) || !guest::read(state + layout::kStateSession, session) || town_loads(state)) {
        g_world = 0;
        g_high = true;
        return;
    }
    session &= 1;
    using settings::Key;
    const bool on = !session && settings::live_bool(Key::BigStacks) && !g_vanilla;
    const uint32_t world = 1u | session << 1 | uint32_t{on} << 2 | uint32_t{stage} << 8;
    const bool changed = world != g_world;
    g_world = world;
    if (changed) {
        g_high = true;
        g_none = false;
        g_place = g_slot = g_left = 0;
        NXLOG_I(kTag, "bigger stacks: %s, Link Play %u, stage %u", on ? "on" : "off", session, stage);
    }
    if (on || g_none) return;
    // A held item: the screen works on a copy of the bag and the box, and writes it back. In Link Play: only the host, before others come.
    const bool may_split = !rd<uint16_t>(g_base + layout::kItemTempFlag) &&
                           (!session || (changed && !(guest::call(c, g_base + layout::kOnline, 0) & 1)));
    look(c, root, changed ? kAllSlots : kPerFrame, may_split);
}

void install(const FeatureInstall& in) {
    g_base = in.base;
    g_vanilla = settings::live_bool(settings::Key::Vanilla);
    if (!in.hooks.add_entry(in.base + layout::kLoaderStep, &hook_loader)) {
        NXLOG_W(kTag, "bigger stacks: the loader hook was refused, the limit stays %u", kBig);
        g_stuck = true;
    }
    for (const uint64_t at : kReads) in.hooks.add_mid(in.base + at, &hook_limit);
}

}  // namespace
// In Vanilla Mode too: it keeps the large stacks a save already has.
const Feature kBigStacksFeature = {.name = "big_stacks", .install = &install, .game_frame = &game_frame, .in_vanilla = true};

}  // namespace nxrt::games::pkp
