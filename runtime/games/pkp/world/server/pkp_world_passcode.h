// SPDX-License-Identifier: GPL-3.0-or-later
// World server: passcode boxes belong to the player who placed them (modding-docs world-server/P7F-NOTES.md, plan 3.5). The game
// keeps one owner per box, a 16-byte user id (save root + layout::kPasscodeBoxes records, in the shared region, so every client has
// them), taken from the user-id getter layout::kUserIdOf at placement (0x7784a0, which also refuses a second box for the same id)
// and compared by the owner test 0x784800. Offline that getter answers the save's own id for every player, so on the server every
// box was the server's, every player its owner, and the world held one box. Its two passcode callers (told apart by the return
// address) now get the id of the player the game passes: a seated player's UUID (32 hex digits = the 16 bytes); the server's own
// player and every other caller keep the game's answer. The records are logged when they change.
// Game thread only (install, game_frame, the hook).
#pragma once
#include <cstdint>

#include "core/pkp_hook_set.h"

struct Ctx;

namespace nxrt::games::pkp::world::server::passcode {

inline constexpr unsigned kScanFrames = 60;   // the records are compared (and a change logged) once in this many game frames

void install(HookSet& hooks, uint64_t base);
void stop();
void game_frame(::Ctx* c, bool stage_up);

}  // namespace nxrt::games::pkp::world::server::passcode
