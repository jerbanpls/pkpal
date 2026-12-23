// SPDX-License-Identifier: GPL-3.0-or-later
// World server mode: the one bag and the money as the game keeps them for this process's own player (save root + kSaveCommon +
// kBagOffline, layout::kBagWholeSlots slots of items::kSlotSize; money save root + kSaveMoney). The server swaps a player's own bag in
// around that player's intent (the game's bag code, item bar and pickups all work on this one bag: offline, the selectors take it); a
// client writes the server's record of its bag here. Only the payload (item word bits 0..30, count) is read and written; every slot
// keeps its vtable (pkp_items.h). Game thread only.
#pragma once
#include <cstdint>
#include <vector>

#include "world/proto/pkp_world_proto.h"

namespace nxrt::games::pkp::world::bag {

struct Contents {
    uint32_t money = 0;
    std::vector<proto::BagSlot> slots;   // proto::kBagSlots
};

bool read(uint64_t base, Contents* out);           // false before the save root is up
bool write(uint64_t base, const Contents& in);     // false before the save root is up or for a bag of another size
// Items and counts, order ignored: true when both hold the same stacks (a rearranged bag).
bool same_items(const std::vector<proto::BagSlot>& a, const std::vector<proto::BagSlot>& b);
int used(const std::vector<proto::BagSlot>& s);   // slots holding an item
// The first slot holding `item` (word bits 0..30 equal) with a count; -1 if none.
int find(const std::vector<proto::BagSlot>& s, uint32_t item);

}  // namespace nxrt::games::pkp::world::bag
