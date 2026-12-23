// SPDX-License-Identifier: GPL-3.0-or-later
// Clean-room terminal client server-driven area travel follower (Phase F7, zero cut hooks).
// Follows server Travel Ask -> Begin -> Go -> Ready -> Done, updating the save image overlay and filing the
// server's trip inside OwnerScope when Go arrives.
#pragma once
#include <cstdint>
#include <vector>

#include "core/pkp_hook_set.h"
#include "world/proto/pkp_world_proto.h"

struct Ctx;

namespace nxrt::games::pkp::world::terminal::travel {

void install(HookSet& hooks, uint64_t base);
void start(uint64_t base);
void stop();

// Main thread: server Travel message.
void on_message(const proto::Travel& t);

// Main thread: true while holding positions between Begin and Done.
bool holding();

// Main thread: drains outgoing Vote / Ready messages.
std::vector<proto::Travel> take_outgoing();

// Game thread (inside OwnerScope): files Go's trip and detects when the new stage is up.
void game_frame(::Ctx* c, bool stage_up);

}  // namespace nxrt::games::pkp::world::terminal::travel
