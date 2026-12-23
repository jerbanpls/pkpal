// SPDX-License-Identifier: GPL-3.0-or-later
// World server: photo histories and island photo slots (H15, kind 30).
// Replays Photo intents from clients in the acting player's scope:
//   - TookSubject: sets bit 0 of R+0x6fab09 + subject and calls kHistoryReport(4, subject);
//     regions::game_frame streams the FieldDelta to all clients.
//   - PlaceSlot: writes the image bytes into stage photo slot R+0x1232b40 (persisted in STGDAT)
//     and broadcasts Photo::PlaceSlot to all other connected clients so they see it immediately.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

#include "world/proto/pkp_world_proto.h"

struct Ctx;

namespace nxrt::games::pkp::world::server::photo {

struct Broadcast {
    unsigned from_slot = 0;   // sender pm_slot (skip echo back to sender)
    uint8_t stage = 0;        // stage whose R+0x1232b40 holds this slot (H19)
    std::string who;          // sender name for logs
    proto::Photo photo;
};

void start(uint64_t base);
void stop();
// Main thread: enqueue a Photo intent received from `pm_slot`.
void push(unsigned pm_slot, const std::string& who, proto::Photo p);
// Main thread: take pending PlaceSlot broadcasts to send to peers in the same stage.
std::vector<Broadcast> take_broadcasts();
// Main thread: the PlaceSlot photos placed this run on the server's current stage (a joiner's catch-up at stream start, H19).
std::vector<proto::Photo> catchup_for_current_stage(uint8_t* out_stage = nullptr);
// Game thread: replay queued Photo intents inside the acting player's scope.
void game_frame(::Ctx* c, bool stage_up);

}  // namespace nxrt::games::pkp::world::server::photo
