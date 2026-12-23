// SPDX-License-Identifier: GPL-3.0-or-later
// World server bot client: what the bot knows of the world's save from the server's field deltas and its player data (modding-docs
// world-server/P6-NOTES.md). The bot keeps only the bytes the deltas brought (save root offsets) and logs what they mean where it
// knows: the store slots (P6a, a container move), and (P6b) the general request entries, the unique request records and the quest
// words, each change as "was -> now" (the catch-up at the join: the first kCatchUpLines changes only, then a count). Its own claims and
// friendship rows (PlayerData) are logged whole. `peek` prints raw bytes for the rig.
#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <string>

#include "world/proto/pkp_world_proto.h"

namespace nxrt::games::pkp::world::bot {

class View {
public:
    static constexpr size_t kCatchUpLines = 40;
    explicit View(std::string name) : name_(std::move(name)) {}
    void field_delta(const proto::FieldDelta& d);
    void player_data(const proto::PlayerData& p);
    void peek(uint32_t at, size_t n) const;

private:
    unsigned byte(uint32_t at) const;
    bool have(uint32_t at) const { return bytes_.count(at) != 0; }
    void log_store_run(const proto::FieldDelta& d, const proto::FieldRun& r);
    std::string name_;
    std::map<uint32_t, uint8_t> bytes_;   // save root offset -> byte, as the deltas brought it
    std::map<uint16_t, std::array<uint8_t, proto::kFriendBytes>> friends_;
};

}  // namespace nxrt::games::pkp::world::bot
