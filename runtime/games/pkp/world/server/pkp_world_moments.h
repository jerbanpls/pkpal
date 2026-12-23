// SPDX-License-Identifier: GPL-3.0-or-later
// World server: server-queued presentation moments forwarded to the acting client (H16, kind 31).
// Hooks the three server-only scenes/notices that headless servers queue where nobody watches:
//   - Dex registered scene: layout::kDexScene (0x3b9060: slot, &actor_id)
//   - Learned-recipe notice: layout::kRecipeLearn (0x2e7240: when new && !quiet -> client plays 0x2f5480)
//   - Habitat found scene: layout::kHabitatScene (0x45f2a0: slot, habitat, placed, flag)
// Identifies the acting player from acting::current_slot() and queues a Moment for that client.
#pragma once
#include <cstdint>
#include <vector>

#include "core/pkp_hook_set.h"
#include "world/proto/pkp_world_proto.h"

namespace nxrt::games::pkp::world::server::moments {

struct Outgoing {
    unsigned slot = 0;
    proto::Moment moment;
};

void install(HookSet& hooks, uint64_t base);
void stop();
// Main thread: take queued Moment messages to send to their acting clients.
std::vector<Outgoing> take_out();

}  // namespace nxrt::games::pkp::world::server::moments
