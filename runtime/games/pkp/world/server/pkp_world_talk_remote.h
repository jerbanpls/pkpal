// SPDX-License-Identifier: GPL-3.0-or-later
// World server: unified remote-UI talk command dispatcher (0x42 bag picker, 0x43/0x71/0xcf qty pickers,
// 0x4a item variant, 0x05 tutorial, 0x25/0x39/0xca info cards, 0x3a status, 0x8a/0x8b materials, 0x8c/0x8d/0x8e banners).
#pragma once
#include <cstdint>
#include <vector>

#include "world/proto/pkp_world_proto.h"

struct Ctx;

namespace nxrt::games::pkp::world::server::talk_remote {

struct WaitState {
    uint32_t seq = 0;          // non-zero while waiting for client AnswerType::UiResult
    uint32_t cmd_id = 0;
    proto::RemoteUiKind kind = proto::RemoteUiKind::None;
    uint32_t max_val = 0;      // clamped max for QuantityPicker
    uint32_t tip_id = 0;       // tip id for Tutorial (0x05)
    std::vector<uint8_t> mask; // 17-byte 130-slot eligibility bitmask for BagPicker (0x42)
    double started_s = 0.0;
    bool done = false;
    uint8_t res_status = 0;
    uint8_t res_count = 0;
    uint32_t res_vals[6] = {};
};

// Returns true if `cmd_id` is handled by the unified remote-UI pipeline (vs stub/instant-0).
bool handles(uint32_t cmd_id);

// Called from talks::on_dispatch inside the acting player's scope.
// Returns 1 while waiting for the client's UiResult, or 0 once completed (or when fire-and-forget / pre-check skipped).
// Sets `*emit_out = true` and populates `*out` when a PresentType::RemoteUi must be sent to the causer.
uint64_t dispatch(::Ctx* c, uint64_t base, uint32_t talk_id, uint16_t chara, unsigned lane, uint64_t runner, uint64_t cmd,
                  uint32_t cmd_id, uint32_t* next_seq, WaitState* ws, double now_s, proto::Present* out, bool* emit_out);

// Delivers a client's AnswerType::UiResult to an active wait; returns true if matched.
bool on_answer(WaitState* ws, const proto::Answer& a);

// Synthesizes a cancelled UiResult on orphan or timeout so a talk never stalls.
void cancel(WaitState* ws, const char* why, uint32_t talk_id);

}  // namespace nxrt::games::pkp::world::server::talk_remote
