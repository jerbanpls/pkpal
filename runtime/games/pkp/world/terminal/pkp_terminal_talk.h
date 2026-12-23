// SPDX-License-Identifier: GPL-3.0-or-later
// Clean-room terminal client talk presentation: drives Pokopia's native Talk (0xa9) and Choice (0x27) windows
// via kWin* guest calls using server-expanded UTF-8 text, and sends only Answer (Advance / Choice).
// Speaker-only: never shows watcher dialogues, never runs remote runner images, never emits UiDone, and never writes R.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

#include "world/proto/pkp_world_proto.h"

struct Ctx;

namespace nxrt::games::pkp::world::terminal::talk {

#if NXRT_TESTTOOLS
struct Snapshot {
    bool open = false;
    bool is_choices = false;
    uint32_t talk_id = 0;
    uint16_t chara = 0;
    std::string message;
    std::vector<std::string> choices;
};
#endif

void clear();
bool open();
#if NXRT_TESTTOOLS
Snapshot snapshot();
#endif

// Main thread: server Present message (speaker-only).
void on_present(const proto::Present& p);

// Game thread (called OUTSIDE OwnerScope so the write-wall verifies zero R writes).
void game_frame(::Ctx* c, uint64_t base, bool stage_up);

// Main thread: drains queued Answer messages to send reliably to recompia-server.
std::vector<proto::Answer> take_answers();

}  // namespace nxrt::games::pkp::world::terminal::talk
