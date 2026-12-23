// SPDX-License-Identifier: GPL-3.0-or-later
// World server mode: what a bag item places and the placed parts of the world, as server and client read them (modding-docs
// world-server/P4-NOTES.md P4b; layout constants in core/pkp_layout.h, World server P4b).
//   items  an item's record says what it is (kind byte: 1 a block, 2 a placed part) and, for a block item, which block it places.
//   parts  a placed part (furniture, decorations, fences ...) has one record in the world's part pool; every cell it covers holds its
//          handle, its anchor cell is where the record says. The item a part is picked up as comes from the parts table (kPartItem).
// Game thread only (some lookups call the guest).
#pragma once
#include <cstdint>

struct Ctx;

namespace nxrt::games::pkp::world::placing {

struct ItemPlaces {
    uint8_t kind = 0;     // layout::kItemKindBlock / kItemKindPart / other; 0: no record
    uint16_t block = 0;   // a block item's block id
};
ItemPlaces item_places(::Ctx* c, uint64_t base, uint32_t item_id);

// The pool record of the part covering the cell, 0 for none (or an unloaded chunk). anchored_here: only a part whose anchor is this cell.
uint64_t part_at(uint64_t base, int x, int y, int z, bool anchored_here);
uint16_t part_id(uint64_t rec);
// The anchor cell of a part's record (layout::kPartAnchor).
bool part_anchor(::Ctx* c, uint64_t base, uint64_t rec, int16_t out[3]);
// The item id a part is picked up as (layout::kPartItem); 0 for none.
uint32_t part_item(::Ctx* c, uint64_t base, uint16_t part);

}  // namespace nxrt::games::pkp::world::placing
