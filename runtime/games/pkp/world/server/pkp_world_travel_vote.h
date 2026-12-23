// SPDX-License-Identifier: GPL-3.0-or-later
// World server: the travel vote's rule (owner call O1, modding-docs world-server/P7-NOTES.md). Every connected player is asked; the move
// passes once all said yes, or kVoteSeconds passed with no No (a player who did not answer counts as yes); a single No ends it at once
// and names who said it. A player who leaves during the vote no longer counts. Pure logic, main thread; each decision is logged.
#pragma once
#include <array>
#include <cstdint>
#include <string>

#include "world/proto/pkp_world_proto.h"

namespace nxrt::games::pkp::world::server::travel_vote {

inline constexpr double kVoteSeconds = 30.0;
inline constexpr int kVoters = 4;   // PM slots

enum class Outcome : uint8_t { Pending, Passed, Refused };

class Vote {
public:
    // A vote on move `id` among the slots marked in `voters` (names for the logs), from now_s.
    void start(uint32_t id, const std::array<bool, kVoters>& voters, const std::array<std::string, kVoters>& names, double now_s);
    bool running() const { return running_; }
    uint32_t id() const { return id_; }
    // A player's answer (None is a "no answer" that is logged and waits on). False when it is not a voter of this vote.
    bool answer(unsigned slot, proto::TravelVote v, double now_s);
    void drop(unsigned slot, const char* why);   // the player left: it no longer counts
    // Pending until decided; Refused: *who = the names of those who said no. The vote ends on a decision.
    Outcome decide(double now_s, std::string* who);
    double left_s(double now_s) const;   // seconds before the non-voters count as yes
    void cancel(const char* why);         // ended with no decision (the move was called off)

private:
    bool running_ = false;
    uint32_t id_ = 0;
    double since_s_ = 0;
    std::array<bool, kVoters> voter_{};
    std::array<proto::TravelVote, kVoters> said_{};
    std::array<std::string, kVoters> name_{};
};

}  // namespace nxrt::games::pkp::world::server::travel_vote
