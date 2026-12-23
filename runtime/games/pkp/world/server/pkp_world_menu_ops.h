// SPDX-License-Identifier: GPL-3.0-or-later
// World server: the menu operations a player sends as intents (modding-docs world-server/P6-NOTES.md; re/R7-UI.md). Each runs inside the
// player's acting scope (pkp_world_actions.h runs the scope; its bag and money are the game's), through the game's own logic function,
// so money, stock, records and recipes move as the game moves them; what changed in the shared regions reaches every client as field
// deltas (pkp_world_regions.h), the bag and money as the player's record.
//   buy        the shop's buy (layout::kShopBuy) with the client's entry, count and flag for screen player 0 (the acting player); refused
//              when the game did not buy (no money, no stock, a full bag).
//   claim      challenge `id` (1..kChallengeMax): each player claims each challenge once (owner default). The world's state byte says
//              done (3) or claimed (4) by someone; a player who has not claimed it yet may while it is 3 or 4 (at 4 it is set back to 3
//              for the call). The claim (layout::kChallengeClaim) pays the acting player and sets 4; the id goes into the player's claims
//              (pkp_world_player_data.h). Refused when the challenge is not done or this player claimed it.
//   container  the container screen's commit: the new bag and the container's new slots. Taken when the bag and the container
//              together hold the same items as before (a move, never a gain); the container's slots through the game's container commit
//              (layout::kContainerCommit), the bag as the player's (the scope writes it back as the player's record).
// reset_check (game thread, every kResetFrames): a claimed challenge whose world state went back under done (the game reopened it) is
// dropped from every player's claims, logged.
#pragma once
#include <cstdint>
#include <string>

#include "world/proto/pkp_world_proto.h"

struct Ctx;

namespace nxrt::games::pkp::world::server::menu_ops {

inline constexpr int kResetFrames = 120;

// Inside the acting scope of the player in `slot`. True: it ran (*what says what it did); false: refused (*why), nothing changed.
bool run(::Ctx* c, uint64_t base, unsigned slot, const proto::Intent& in, std::string* what, std::string* why);
void reset_check(uint64_t base);
// The world's state byte of challenge id (0 when there is no save root).
uint8_t challenge_state(uint64_t base, uint32_t id);

}  // namespace nxrt::games::pkp::world::server::menu_ops
