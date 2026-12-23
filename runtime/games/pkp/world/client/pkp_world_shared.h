// SPDX-License-Identifier: GPL-3.0-or-later
// World client: the world's shared game data and the player's own on this client (modding-docs world-server/P6-NOTES.md). The session
// layer hands in what the server sent (main thread); the game thread writes it once the world is up:
//   fields       each run of a FieldDelta into the save root (a run outside layout::kSharedRegions is refused, logged); the game's
//                screens read the same bytes, so a shop's stock, a container, a request's state show the server's.
//   player data  the player's own friendship fields into every creature's record (0s for one it never met; the server keeps the
//                world's aggregate for the tally), and its claims: a challenge the world shows claimed (4) that this player has not
//                claimed shows as done (3) here, so it can claim it; one it claimed shows 4. The overlay is written again after every
//                field delta (the world's byte may have come in again).
#pragma once
#include <cstdint>

#include "world/proto/pkp_world_proto.h"

namespace nxrt::games::pkp::world::client::shared {

using WriteObserver = void (*)(uint32_t at, size_t n);
using SaveWriter = bool (*)(uint64_t root, uint32_t off, const void* data, size_t n);

void start(uint64_t base);
void stop();
void set_write_observer(WriteObserver fn);
void set_save_writer(SaveWriter fn);
void on_fields(proto::FieldDelta d);         // main thread
void on_player_data(proto::PlayerData p);    // main thread
void game_frame(bool stage_up);
// H13: game-thread helpers for digest sync-point, claims overlay, and wholesale player-data replace.
uint32_t last_field_seq();
void reapply_claims_overlay();
bool current_claims(std::vector<uint16_t>* out);
void replace_player_data(const proto::PlayerData& p);

}  // namespace nxrt::games::pkp::world::client::shared
