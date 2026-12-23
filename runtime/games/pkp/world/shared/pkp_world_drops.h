// SPDX-License-Identifier: GPL-3.0-or-later
// World server mode: the ground items of the game's drop manager (modding-docs coop/PICKUPS-RE.md, coop-v2/GROUND-ITEMS-RE.md;
// P4-NOTES.md). The server reads its lists to replicate them; a client spawns and removes the server's items through the game's own
// spawn and removal. A ground item is named by its net slot (important list index, or kDropImportantCount + normal list index), the
// same scheme Link Play uses. Game thread only.
#pragma once
#include <cstdint>
#include <vector>

struct Ctx;

namespace nxrt::games::pkp::world::drops {

struct Ground {
    uint16_t net = 0;
    uint64_t entry = 0;     // the runtime entry
    uint32_t item = 0;      // item word
    uint8_t count = 0;
    float pos[3] = {};
};

uint64_t manager(uint64_t base);                  // 0 before the game made it
std::vector<Ground> list(uint64_t base);          // every live ground item (an entry with a save element holding an item)
uint64_t entry_of(uint64_t base, uint16_t net);   // the runtime entry in that net slot, 0 for none
// net slot of a runtime entry of this manager; -1 if it is not one.
int net_of(uint64_t base, uint64_t entry);
// A ground item made through the game's spawn (no owner, not a player drop); the runtime entry, 0 when the game made none.
uint64_t spawn(::Ctx* c, uint64_t base, uint32_t item, uint8_t count, const float pos[3]);
// The item removed through the game's removal (quiet: no Link Play event).
void remove(::Ctx* c, uint64_t base, uint64_t entry);

}  // namespace nxrt::games::pkp::world::drops
