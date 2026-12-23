// SPDX-License-Identifier: GPL-3.0-or-later
// The bag as the mods edit it: reads its stacks, sets a stack's count and adds an item. The switches are the callers' (pkp_item_edit.h).
//
// What it relies on (read from main 2.0.1a and carried over to 3.0.0; the slots are described in pkp_items.h):
//  * Offline the bag is 120 slots at save common + layout::kBagOffline; every slot holds the slot vtable. A bag whose slots do not is not
//    read at all, so a save that is not loaded, or another layout, shows no stacks instead of a guess.
//  * set_count writes only the count byte of a slot that already holds an item, the same 8-byte store the game's own sort does when it
//    merges stacks. add_item (3.0.0 only) also fills empty slots: a slot is empty when its id and its count are both 0. The packed word's
//    bits above the id (13..30, per-item data) are copied from a stack of the same item when the bag has one, else they are 0; the slot
//    keeps its vtable and its own bit 31. Slots the player has not unlocked (layout::kBagCapacity) stay empty. The item history (layout::kItemHistory) is not marked: the item was not picked up.
//  * The count stays within 1 and the game's max stack (layout::kMaxStack), the range the game's own stacking keeps.
//  * While an item is held the bag screen works on a temp copy (layout::kItemTempFlag) that it copies back over the bag; the Settings
//    screen is not the bag screen, but the flag is checked all the same.
//  * Link Play: online the bag is another array and moves go through the game's network requests, so nothing is read or written while a
//    session is open, as host (layout::kIsOnline) or visitor (layout::kOnline too).
#include "ui/pkp_item_edit.h"

#include <algorithm>

#include "core/pkp_guest.h"
#include "core/pkp_items.h"
#include "core/pkp_layout.h"
#include "core/pkp_settings.h"
#include "input/pkp_aim.h"
#include "nxrt/log.h"

namespace nxrt::games::pkp {
namespace {

constexpr const char* kTag = "pkp";

using guest::call;
using guest::ok;
using guest::rd;
using guest::wr;

struct State {
    uint64_t base = 0;
    bool on = false;
} g;

// The bag's slots when it can be edited now, else 0 with the reason in *why.
uint64_t bag_slots(::Ctx* c, const char** why) {
    if (!g.base) return *why = "Not now.", 0;
    if ((call(c, g.base + layout::kIsOnline, 0) & 1) || (call(c, g.base + layout::kOnline, 0) & 1)) return *why = "Not during Link Play.", 0;
    if (call(c, g.base + layout::kCloudIsland, 0) & 1) return *why = "Not on a Cloud Island.", 0;   // the bag there is another one
    if (!aim::player_live()) return *why = "Load your save first.", 0;   // the save data is there at the title too
    const uint64_t save = rd<uint64_t>(g.base + layout::kSaveRoot);
    const uint64_t arr = save ? save + layout::kSaveCommon + layout::kBagOffline : 0;
    if (!arr || !ok(arr, layout::kBagSlots * items::kSlotSize)) return *why = "Load your save first.", 0;
    if (rd<uint8_t>(g.base + layout::kItemTempFlag)) return *why = "Put down the item you are holding first.", 0;
    for (uint32_t i = 0; i < layout::kBagSlots; ++i)
        if (rd<uint64_t>(arr + i * items::kSlotSize) != g.base + layout::kItemSlotVtable) return *why = "Load your save first.", 0;
    return arr;
}

uint32_t max_stack(::Ctx* c) { return std::min<uint32_t>(static_cast<uint32_t>(call(c, g.base + layout::kMaxStack, 0) & 0xffff), 0xff); }

void install(const FeatureInstall& in) {
    g.base = in.base;
    g.on = settings::get_bool(settings::Key::ItemEditor);
    if (g.on) NXLOG_I(kTag, "item editor: on (its rows are in the game's Settings screen)");
}

void remove() { g = State{}; }

}  // namespace

namespace item_edit {

bool enabled() { return g.on; }

Bag read_bag(::Ctx* c) {
    Bag b;
    const uint64_t arr = bag_slots(c, &b.why);
    if (!arr) return b;
    b.max_stack = max_stack(c);
    if (!b.max_stack) return b.why = "Load your save first.", b;
    for (uint32_t i = 0; i < layout::kBagSlots; ++i) {
        const uint64_t p = rd<uint64_t>(arr + i * items::kSlotSize + items::kSlotPayload);
        if (!items::id_of(p) || !items::count_of(p)) continue;
        b.stacks.push_back({i, items::id_of(p), items::count_of(p), items::name(c, g.base, items::id_of(p))});
    }
    if (b.stacks.empty()) b.why = "Your bag is empty.";
    return b;
}

bool set_count(::Ctx* c, const Stack& s, uint32_t count) {
    const char* why = "";
    const uint64_t arr = bag_slots(c, &why);
    if (!arr || s.slot >= layout::kBagSlots || count < 1 || count > max_stack(c)) {
        NXLOG_W(kTag, "item editor: slot %u not changed (%s)", s.slot, arr ? "out of range" : why);
        return false;
    }
    const uint64_t at = arr + s.slot * items::kSlotSize + items::kSlotPayload;
    const uint64_t p = rd<uint64_t>(at);
    if (items::id_of(p) != s.id || !items::count_of(p)) {   // the bag changed since it was read
        NXLOG_W(kTag, "item editor: slot %u no longer holds item 0x%x, not changed", s.slot, s.id);
        return false;
    }
    wr<uint64_t>(at, items::with_count(p, count));
    NXLOG_I(kTag, "item editor: slot %u item 0x%x count %u -> %u", s.slot, s.id, items::count_of(p), count);
    return true;
}

std::string name_of(::Ctx* c, uint32_t id) { return g.base ? items::name(c, g.base, id) : std::string(); }

size_t list_addable(::Ctx* c, uint16_t* ids, size_t max) {
    size_t n = 0;
    for (uint32_t id = 1; id <= kAddIdMax && n < max; ++id)
        if (!name_of(c, id).empty()) ids[n++] = static_cast<uint16_t>(id);
    NXLOG_I(kTag, "item editor: %zu of the item ids 1..%u have a record and a name", n, kAddIdMax);
    return n;
}

uint32_t add_item(::Ctx* c, uint32_t id, uint32_t count) {
    const char* why = "out of range";
    const uint64_t arr = bag_slots(c, &why);
    const uint32_t most = arr ? max_stack(c) : 0;
    if (!most || id < 1 || id > kAddIdMax || count < 1) {
        NXLOG_W(kTag, "item editor: item 0x%x x%u not added (%s)", id, count, why);
        return 0;
    }
    if (name_of(c, id).empty()) {   // not an item the game can show
        NXLOG_W(kTag, "item editor: item 0x%x not added, it has no record or no name", id);
        return 0;
    }
    const auto payload = [arr](uint32_t slot) { return arr + slot * items::kSlotSize + items::kSlotPayload; };
    uint32_t left = count;
    uint64_t word = id;   // the new stacks' packed word
    for (uint32_t i = layout::kBagSlots; i-- > 0;) {
        const uint64_t p = rd<uint64_t>(payload(i));
        if (items::id_of(p) == id && items::count_of(p)) word = items::moved_of(p);   // the first stack's, in slot order
    }
    for (uint32_t i = 0; i < layout::kBagSlots && left; ++i) {   // the stacks of this item
        const uint64_t p = rd<uint64_t>(payload(i));
        const uint32_t have = items::count_of(p);
        if (items::id_of(p) != id || !have || have >= most) continue;
        const uint32_t put = std::min(most - have, left);
        wr<uint64_t>(payload(i), items::with_count(p, have + put));
        left -= put;
        NXLOG_I(kTag, "item editor: slot %u item 0x%x count %u -> %u", i, id, have, have + put);
    }
    const uint32_t unlocked = std::min<uint32_t>(call(c, g.base + layout::kBagCapacity, 0) & 0xff, layout::kBagSlots);
    for (uint32_t i = 0; i < unlocked && left; ++i) {   // then the empty slots the player has
        const uint64_t p = rd<uint64_t>(payload(i));
        if (items::id_of(p) || items::count_of(p)) continue;
        const uint32_t put = std::min(most, left);
        wr<uint64_t>(payload(i), items::moved_into(p, items::with_count(word, put)));
        left -= put;
        NXLOG_I(kTag, "item editor: empty slot %u gets item 0x%x x%u", i, id, put);
    }
    if (left) NXLOG_W(kTag, "item editor: item 0x%x: %u of %u added, the bag is full", id, count - left, count);
    return count - left;
}

}  // namespace item_edit

const Feature kItemEditFeature = {.name = "item_edit", .install = &install, .remove = &remove};

}  // namespace nxrt::games::pkp
