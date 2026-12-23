// SPDX-License-Identifier: GPL-3.0-or-later
// World server mode: residents (every kind-2 actor: creature, NPC, wild) through the game's own spawn and removal (modding-docs
// world-server/re/R5-ENTITIES.md 2, P2D-NOTES.md). Game thread only (guest calls). A resident is named by its CharacterStatus index
// ("chara", < layout::kCharaCount), the same on server and client.
//
// The server sends a resident's record with its spawn: the CharacterStatus row (position, heading, data id, flags) and the two AIState
// bytes the game's spawn checks (kind, roster flag). A client that has no actor for it writes that record into its own stage data and
// spawns it with the game's spawn path, which places it at the record's position and builds the model from the data id; the server's
// stream drives it from then on.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

struct Ctx;

namespace nxrt::games::pkp::world::residents {

inline constexpr size_t kRecordBytes = 0x32;   // CharacterStatus row (0x30), AIState kind, AIState roster flag

// The record of `chara` (empty when the stage data is not there).
std::vector<uint8_t> record(uint64_t base, uint32_t chara);
// The alive kind-2 actor of `chara`, or 0.
uint64_t actor_of(uint64_t base, uint32_t chara);
// The alive kind-2 actor whose actor id (layout::kPlayerActorId) is `id`, or 0 (ids differ between processes; chara does not).
uint64_t actor_by_id(uint64_t base, uint16_t id);
// A resident actor's chara, or layout::kCharaCount when `actor` is not one.
uint32_t chara_of(uint64_t base, uint64_t actor);
// `rec` (a record()) written into this process's stage data, then the game's spawn: the actor, or 0 with *why.
uint64_t spawn(::Ctx* c, uint64_t base, uint32_t chara, const std::vector<uint8_t>& rec, std::string* why);
// The game's removal of a resident actor (any kind-2 actor). False (with *why) when `actor` is not one.
bool remove(::Ctx* c, uint64_t base, uint64_t actor, std::string* why);

}  // namespace nxrt::games::pkp::world::residents
