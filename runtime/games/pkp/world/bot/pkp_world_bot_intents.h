// SPDX-License-Identifier: GPL-3.0-or-later
// World server bot client: the intents a bot sends, built as a real client's cut points would send them (modding-docs world-server/
// P4-NOTES.md, P5-NOTES.md, P6-NOTES.md). Each returns the intent (seq left 0: the bot numbers it when it sends) and a short text for
// the log. The bot applies nothing itself: the server acts each intent out.
#pragma once
#include <array>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include "world/proto/pkp_world_proto.h"

namespace nxrt::games::pkp::world::bot::intents {

struct Built {
    proto::Intent in;
    std::string what;
};

// break: the break leaf's arguments for (x, y, z); w0 = the member index unless kv names it; kv: x4, w5, w6, w7, s0..s6 (the stack words;
// a real client's values are in its "cuts: break leaf" log line).
Built break_cell(int member, int x, int y, int z, const std::map<std::string, uint64_t>& kv);
// place: block at (x, y, z) from bag item `item` with the placement's own record (-1.0, the actor id 0x1000 | member + 1, flags 0x1029 =
// the offline kind 9 | 0x1020, rotation 0, 0xff000000).
Built place(int member, int x, int y, int z, uint16_t block, uint32_t item);
// placepart: part at (x, y, z) facing dir with the game's default descriptor; remove_first: the part at the anchor is removed first (the
// player's placement's arguments for it: w4 1, the stack byte +0x70 0xff).
Built add_part(int x, int y, int z, uint16_t part, uint8_t dir, bool remove_first);
Built pick_up_part(int x, int y, int z, uint16_t part);
Built pickup(uint16_t net, uint32_t item);
Built drop(uint8_t bar, uint8_t count);
Built talk(uint16_t chara);
// P6a: Buy {screen player, entry, count, flag}, Claim {id}.
Built menu(proto::IntentType t, std::array<uint32_t, 4> args);
// P6a: `count` of bag slot `bag_slot` into the container's first slot. False (with *why) when the bag record does not hold them.
bool container(const std::vector<proto::BagSlot>& bag, uint32_t kind, uint32_t type, uint32_t id, size_t bag_slot, uint8_t count, Built* out,
               std::string* why);
// H6: building kit press / start / recall / complete at object key (x, y, z).
Built build_kit(int x, int y, int z, proto::BuildAction action);

}  // namespace nxrt::games::pkp::world::bot::intents
