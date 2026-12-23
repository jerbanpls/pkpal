// SPDX-License-Identifier: GPL-3.0-or-later
// World server: the server's own player's mode word (pkp_world_mode_stack.h).
#include "world/server/pkp_world_mode_stack.h"

#include "core/pkp_guest.h"
#include "core/pkp_layout.h"
#include "nxrt/log.h"
#include "world/proto/pkp_world_proto.h"
#include "world/server/pkp_world_bodies.h"

namespace nxrt::games::pkp::world::server::mode_stack {
namespace {

using proto::kTag;
namespace L = layout;

uint64_t g_seen = 0;   // the stack last logged (a line per new stack, not per frame)

}  // namespace

void game_frame(uint64_t base) {
    const uint64_t ms = guest::rd<uint64_t>(base + L::kLocalPlayerStates);
    if (!ms) return;
    const uint32_t n = guest::rd<uint32_t>(ms), word = guest::rd<uint32_t>(ms + L::kLocalPlayerState);
    if (n != 0 || word != 0) {
        if (ms != g_seen) {
            g_seen = ms;
            NXLOG_I(kTag, "mode stack 0x%llx: player 0 mode word %u, %u entries; left as it is", static_cast<unsigned long long>(ms),
                    word, n);
        }
        return;
    }
    const uint32_t def = guest::rd<uint32_t>(ms + L::kModeStackDefault);
    guest::wr<uint32_t>(ms + L::kLocalPlayerState, def);
    NXLOG_I(kTag, "mode stack 0x%llx: player 0 mode word 0 -> %u (the empty stack's default; the server has no UI to push a mode, "
            "and the autosave gate refuses mode 0; slot 0 %s)%s", static_cast<unsigned long long>(ms), def,
            bodies::slot0_seated() ? "SEATED by 4th player" : "idle", ms == g_seen ? " again" : "");
    g_seen = ms;
}

}  // namespace nxrt::games::pkp::world::server::mode_stack
