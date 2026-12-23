// SPDX-License-Identifier: GPL-3.0-or-later
// Clean-room terminal client raw input & camera ray reader (Phase F5, Allowlist A3 & A4).
// Reads raw mapped pad buttons from the input manager and the follow camera's eye/look-at ray, plays unconditional own
// A3 swing animations on Primary/Secondary, and queues RawInput messages for the server. Zero target-picking logic.
#pragma once
#include <cstdint>
#include <vector>

#include "world/proto/pkp_world_proto.h"

struct Ctx;

namespace nxrt::games::pkp::world::terminal::input {

void start(uint64_t base);
void stop();

// Game thread: reads raw button edges, routes to open UI/talk or queues RawInput, and refreshes the camera ray.
void game_frame(::Ctx* c, bool stage_up);

// Game thread: queues a server-authoritative drop command for a specific bag slot (from native 0x8d drop intercept).
void queue_drop(uint8_t bar_slot, uint8_t count = 1);

// Game thread: notifies the server of the active bag/hotbar slot (from native 0x2e8678 / 0x2ec198 intercepts).
void notify_bar_slot(uint16_t bag_slot);

// Game thread: notifies the server of the active ability (from native 0x2f85f0 intercept).
void notify_ability(uint8_t ability);

// Game thread: queues a server-authoritative RawButton command (e.g. from native drop pickup intercept).
void queue_button(proto::RawButton button, uint16_t arg = 0);

// Game thread: queues a server-authoritative menu intent (native Shop Buy, Challenge Claim, etc.).
void queue_intent(const proto::Intent& in);

// Main thread: latest camera look ray for 20 Hz Position messages (returns false if unavailable).
bool camera_ray(float origin[3], float dir[3]);

// Main thread: drains queued RawInput & Intent messages to send reliably to recompia-server.
std::vector<proto::RawInput> take_inputs();
std::vector<proto::Intent> take_intents();

}  // namespace nxrt::games::pkp::world::terminal::input
