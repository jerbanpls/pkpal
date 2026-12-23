// SPDX-License-Identifier: GPL-3.0-or-later
// World bot: area travel (P7, modding-docs world-server/P7-NOTES.md). A bot asks for a move (`travel <stage>`: a map departure by stage)
// and answers the server's Ask by its vote policy (`vote yes|no|none`, default yes; none = no answer, the server counts it as yes after
// its wait), kAnswerDelay after the Ask. Begin stops its walk (the bot drops what it saw of the old area); Go is answered with Ready at
// once (a bot has no game to load); Done ends the move (the server's Place, sent just before, restarts the walk). Every message logged.
#pragma once
#include <string>
#include <vector>

#include "world/proto/pkp_world_proto.h"

namespace nxrt::games::pkp::world::bot {

class Traveller {
public:
    static constexpr double kAnswerDelay = 1.0;
    explicit Traveller(std::string name) : name_(std::move(name)) {}
    void policy(proto::TravelVote v);
    proto::Travel request(uint8_t stage) const;
    // H8: Dream Island enter / leave requests.
    proto::Travel dream_enter(uint32_t seed, uint16_t theme, uint8_t themed) const;
    proto::Travel dream_leave() const;
    // A Travel from the server: what to send at once (Ready); *began set on a Begin (the caller forgets the old area).
    std::vector<proto::Travel> on_message(const proto::Travel& t, double now_s, bool* began);
    std::vector<proto::Travel> due(double now_s);   // a vote whose delay ran out
    bool holding() const { return holding_; }

private:
    std::string name_;
    proto::TravelVote policy_ = proto::TravelVote::Yes;
    bool holding_ = false;
    bool vote_due_ = false;
    double vote_at_ = 0, begin_s_ = 0;
    proto::Travel ask_;
};

}  // namespace nxrt::games::pkp::world::bot
