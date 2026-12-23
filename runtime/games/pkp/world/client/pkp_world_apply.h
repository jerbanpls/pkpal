// SPDX-License-Identifier: GPL-3.0-or-later
// World client: the server's world changes on this client (modding-docs world-server/PLAN.md 6.2, 6.3, D9; P4-NOTES.md). The session
// layer hands in what the server sent (main thread); the game thread applies it:
//   cells   each row (the server's serialized cell: block and anchored placed part) through the game's cell apply
//           (world/shared/pkp_world_cells.h), as a Link Play member applies the host's cells; it adds, removes or turns the part and sets
//           the block. The client's own cut hooks (pkp_world_cuts.h) let these writes through while applying() is true.
//   items   every server ground item has a client entry: one this client already has (its world came from the server's save: same item
//           within kAdoptUnits) is adopted, else one is spawned through the game's spawn; a despawn removes it through the game's removal.
//   bag     the server's record of this player's bag and money is written into the game's one bag (world/shared/pkp_world_bag.h) and
//           the item bar told to read it again. A bag that drifts from the record (a local change that was no intent, P4 cuts only
//           break / place / pickup / drop / bag order) for kDriftFrames frames gets the record written again, logged; a rearranged
//           bag (same items) is left for the cuts to send as a bag order.
#pragma once
#include <cstdint>
#include <vector>

#include "world/proto/pkp_world_proto.h"

struct Ctx;

namespace nxrt::games::pkp::world::client::apply {

inline constexpr float kAdoptUnits = 30.0f;
inline constexpr int kDriftFrames = 60;

void start(uint64_t base);
void stop();
// Main thread.
void on_cells(const proto::CellDelta& d);
void on_item_spawn(const proto::EntitySpawn& s);
void on_item_despawn(uint16_t net);
void on_record(const proto::PlayerRecord& r);
void on_photo(proto::Photo p);
// P7: an area travel began: the old area's queued cells and items are dropped, the ground item map goes once the stage is down.
void on_travel();
// Game thread.
void game_frame(::Ctx* c, bool stage_up, bool logic_off);
int net_of(uint64_t client_entry);     // the server's net slot of this client's ground item entry; -1 for one the server never sent
// The server's last record of this player's bag (false before one came) and its record version (P6c: what an Outcome starts from).
bool server_bag(std::vector<proto::BagSlot>* out, uint32_t* version = nullptr);
bool server_money(uint32_t* out);   // the record's money (false: no record yet)

}  // namespace nxrt::games::pkp::world::client::apply
