// SPDX-License-Identifier: GPL-3.0-or-later
// Server ActingScope Command Executor (Phase F5): resolves 20 Hz look rays into authoritative Prompts and executes
// RawInput requests (Primary, Secondary, Interact, DPadUp, DPadDown, OpenBag/Craft/Shop/Claims, HotbarSlot) inside ActingScope.
#pragma once
#include <cstdint>
#include <vector>

#include "world/proto/pkp_world_proto.h"

struct Ctx;

namespace nxrt::games::pkp::world::server::executor {

struct PromptOut {
    int slot = -1;
    proto::Prompt prompt;
};

struct CueOut {
    int slot = -1;   // -1 = broadcast to all connected players
    proto::Cue cue;
};

void start(uint64_t base);
void stop();
void on_leave(int slot);

// Main thread: updates the player's latest 20 Hz look ray / queues a RawInput.
void on_position(int slot, const proto::Position& p);
void on_raw_input(int slot, proto::RawInput in);

// Game thread (30 Hz): resolves Prompts on ray changes and executes queued RawInput commands inside ActingScope.
void game_frame(::Ctx* c, bool stage_up);

std::vector<PromptOut> take_prompts();
std::vector<CueOut> take_cues();

}  // namespace nxrt::games::pkp::world::server::executor
