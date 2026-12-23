// SPDX-License-Identifier: GPL-3.0-or-later
// World server: the message window of a talk the server runs for a player (modding-docs world-server/P5-NOTES.md, P5a / P5b). The
// server has no screen (null GPU) and the player answering is on another PC, so the window calls the game's message body
// (layout::kMessageBody) makes on such a talk's lane are answered here instead: entry hooks on every one of them (layout::kWin*, the
// window's slot w0 = the lane) that, while a talk's window is live on that lane, keep a small window state of the talk's own and record
// what the script asked to show; on any other lane they let the game's own window code run.
//   talks      each talk has its own window (keyed by its id): lane 0 runs one talk, lane 1 runs several by the lane-image swap
//              (pkp_world_talk_lanes.h), so the talks module says which talk's window is live on a lane (bind / select / release).
//   open / next / timed   the message object (x1, proto::kMessageBytes) is copied and shown (a Shown of type Message); the window is up
//                         and "showing" until the causer's Advance for that message (or the talk's deadline answer, pkp_world_talks.h).
//   choices               the list (x1, proto::kChoiceListBytes) is read and shown (Choices); the pick waits for the causer's Choice.
//   texts                 the message's text and every choice's text, resolved for the causer (pkp_world_talk_text.h), go with it.
//   close / close style   the window goes down (Close).
//   showing, picked, ...  answered from that state; kWinAuto says 0 on a bound lane (the body's step 3 waits for the Advance).
// The handle open returns (kept at runner + 0x1fec) is the message's sequence number. Game thread only (the hooks run inside the lane's
// runner tick).
#pragma once
#include <cstdint>
#include <string>
#include <vector>

#include "core/pkp_hook_set.h"
#include "world/proto/pkp_world_proto.h"

namespace nxrt::games::pkp::world::server::talk_window {

inline constexpr unsigned kLanes = 2;

struct Shown {
    uint32_t talk = 0;   // the talk whose window showed it
    unsigned lane = 0;
    proto::PresentType type = proto::PresentType::Message;   // Message, Choices or Close
    uint32_t seq = 0;
    uint8_t mode = 0;
    std::vector<uint8_t> msg;
    std::vector<uint32_t> kinds;
    std::vector<uint16_t> ids;
    uint8_t tail[proto::kChoiceTail] = {};
    uint32_t value = 0;
    std::vector<proto::TextPair> texts;
};
// What a talk's window waits on: an Advance for message `seq`, or a Choice of `n` entries for list `seq` (`cancel`: the list's cancel
// index, the default answer).
struct Wait {
    proto::PresentType type = proto::PresentType::Message;
    uint32_t seq = 0;
    size_t n = 0;
    unsigned cancel = 0;
};

void install(HookSet& hooks, uint64_t base);
void stop();
// A talk's window is made and live on `lane` (its talk starts there; `causer_name` for the texts' name tags) / made live again (its
// lane-1 image is in) / no talk's window is live on `lane` (the lane's image is out) / gone (the talk ended: a window still up is closed,
// a Close).
void bind(unsigned lane, uint32_t talk, const std::string& causer_name);
void select(unsigned lane, uint32_t talk);
void release(unsigned lane);
void unbind(uint32_t talk);
// What the talks' windows showed since the last call, in order.
std::vector<Shown> take();
bool waiting(uint32_t talk, Wait* w);
// The causer's answer to the talk's wait; false with *why when it answers nothing that waits (another seq, a bad index).
bool answer(uint32_t talk, const proto::Answer& a, std::string* why);
// The window is down in the causer's game after a command that ran there (a Ui wait): it goes down here too (no Close is sent).
void closed_by_causer(uint32_t talk);
bool up(uint32_t talk);
// The talk's calls answered per window function, for its end line.
std::string census(uint32_t talk);

}  // namespace nxrt::games::pkp::world::server::talk_window
