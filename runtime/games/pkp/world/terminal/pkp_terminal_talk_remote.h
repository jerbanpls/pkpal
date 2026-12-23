// SPDX-License-Identifier: GPL-3.0-or-later
// Clean-room terminal client native remote-UI handler for server talk commands (PresentType::RemoteUi).
#pragma once
#include <cstdint>

#include "core/pkp_hook_set.h"
#include "world/proto/pkp_world_proto.h"

struct Ctx;

namespace nxrt::games::pkp::world::terminal::talk_remote {

void install(HookSet& hooks, uint64_t base);
void clear();

// Handles PresentType::RemoteUi on the game thread (opens native UI or closes fire-and-forget overlay).
void on_present(::Ctx* c, uint64_t base, const proto::Present& p);

// Polls an active blocking RemoteUi; when closed, fills `*out` and returns true.
bool poll(::Ctx* c, uint64_t base, proto::Answer* out);

// Closes any open RemoteUi / overlay when a talk ends.
void on_talk_end(::Ctx* c, uint64_t base);

bool active();

}  // namespace nxrt::games::pkp::world::terminal::talk_remote
