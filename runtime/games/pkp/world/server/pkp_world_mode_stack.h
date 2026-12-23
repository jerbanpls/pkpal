// SPDX-License-Identifier: GPL-3.0-or-later
// World server: the server's own player's mode word (P7-NOTES.md, autosave gate). Every stage load after a trip makes a fresh mode
// stack (*(main + layout::kLocalPlayerStates)) whose slot 0 word is 0 until something pushes or pops a mode. On a played game the
// field UI does that; the headless server has none, so the word stays 0 and the autosave gate 0x5ae060 refuses every save (arrival
// saves and autosaves). Each frame, an empty stack with a 0 word gets what the game's own refresh 0x4307c0 writes for an empty stack:
// the slot's default. A stack with entries, or a word already set, is left alone.
#pragma once
#include <cstdint>

namespace nxrt::games::pkp::world::server::mode_stack {

void game_frame(uint64_t base);

}  // namespace nxrt::games::pkp::world::server::mode_stack
