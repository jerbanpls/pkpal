// SPDX-License-Identifier: GPL-3.0-or-later
// World server: building kits and construction tracking (H6).
//
// Ownership (no-roles world): nobody owns a building. Any connected player may press any building kit, deposit materials to start
// construction, recall a worker at state 9, or complete a building. Because the server runs offline (IsOnline false, IsHost true),
// the game's Link Play online owner byte (0x752340 / 0x538f60) never blocks a player's action on the server.
//
// Talk completion (worker confirm talk 0xe20 -> 0xe1f -> script cmd 0x4e -> 0x43e7d8 -> 0x863d48) already runs on the server
// through P5/P6 talks; this module handles kit deposit/start (state 0/1 -> 6), state-9 kit presses (recall 0xa / class 0x327d8d8
// completion 0xc), and generic bot `kit <x> <y> <z>` presses, plus logs every build-record state/step change.
#pragma once
#include <cstdint>
#include <string>

#include "world/proto/pkp_world_proto.h"

struct Ctx;

namespace nxrt::games::pkp::world::server::building {

void start(uint64_t main_base);
void stop();

// Called from pkp_world_actions.cpp inside the acting player's scope.
// Returns true when the game action ran, or false with *why for a Refusal.
bool run(::Ctx* c, uint64_t main_base, unsigned slot, const proto::Intent& in, std::string* what, std::string* why);

// Called once per game frame on the server: logs every build record state/step/worker change.
void game_frame(bool stage_up);

}  // namespace nxrt::games::pkp::world::server::building
