// SPDX-License-Identifier: GPL-3.0-or-later
// The bag as the mods edit it (pkp_item_edit.cpp): the count of a stack, and an item added. Its callers are the item editor's rows of the
// game's Settings screen (pkp_options_items.cpp; [pkp] item_editor, off by default: enabled()) and the cheats (pkp_cheats.cpp), each behind
// its own switch: nothing here but enabled() asks for one. All of it is for the game thread, and the bag is not touched in Link Play.
#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "core/pkp_feature.h"
#include "core/pkp_layout.h"

namespace nxrt::games::pkp {

extern const Feature kItemEditFeature;   // no hooks: its callers call item_edit below

namespace item_edit {

struct Stack {
    uint32_t slot;      // its bag slot
    uint32_t id;        // the item
    uint32_t count;
    std::string name;   // in the game's language; empty when the item has none
};

struct Bag {
    std::vector<Stack> stacks;   // the bag's stacks in slot order; empty when the bag cannot be edited now
    uint32_t max_stack = 0;      // the game's max stack (at most 255: a slot's count is a byte); 0 when the bag cannot be edited now
    const char* why = "";        // stacks is empty: the reason, for the player
};

// The item editor's switch, as the game started with it ([pkp] item_editor).
bool enabled();

// The bag as it is now.
Bag read_bag(::Ctx* c);

// Sets the stack's count (1..max stack). False, and nothing written, when the bag cannot be edited now or the slot no longer holds that
// item.
bool set_count(::Ctx* c, const Stack& s, uint32_t count);

// The highest item id list_addable and add_item take: the game's item history covers the ids below layout::kItemHistoryMax.
constexpr uint32_t kAddIdMax = layout::kItemHistoryMax - 1;

// The item's name in the game's language (may hold markup tags); empty when the item has none.
std::string name_of(::Ctx* c, uint32_t id);

// Every item id of 1..kAddIdMax with an item record and a name in the game's language, in id order, into ids (at most max). The count.
size_t list_addable(::Ctx* c, uint16_t* ids, size_t max);

// Puts count of an item into the bag: tops up its stacks first, then fills empty slots. How many were added, fewer than count when the
// bag is full; 0, and nothing written, when the bag cannot be edited now, the item has no record or name, or the game is not 3.0.0.
uint32_t add_item(::Ctx* c, uint32_t id, uint32_t count);

}  // namespace item_edit
}  // namespace nxrt::games::pkp
