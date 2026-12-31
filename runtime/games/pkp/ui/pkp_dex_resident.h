// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKP2NX contributors
// From a Pokedex entry to the residents of this town that show its creature: what Pokedex Teleport and Resident Finder share.
#pragma once
#include <cstdint>

#include "core/pkp_guest.h"

namespace nxrt::games::pkp::dex_resident {

// The creature of the entry page (layout::kDexPageFrame's x0) while it is open from the list or a habitat; 0 for a new registration.
uint16_t entry_creature(uint64_t page);
// Its open tab (layout::kDexTabLikes ..), 0 when it cannot be read, as the game takes it.
uint32_t entry_tab(uint64_t page);

enum class Town : uint8_t { Ready, None, Online };
// Whether residents can be looked for: None without a loaded town, and on a Cloud Island or a Dream Island. `stage` gets the town.
Town town(::Ctx* c, uint64_t base, uint8_t* stage);

struct Place {
    float pos[4];   // as the save has it: x, y, z, 1
    bool indoors;   // in a room of its own, or waiting off the map
};
// The next resident from `slot` on that shows this creature; false when there is none. `slot` ends behind it. Only after Town::Ready.
bool next(::Ctx* c, uint64_t base, uint32_t creature, uint32_t* slot, Place* out);

}  // namespace nxrt::games::pkp::dex_resident
