// SPDX-License-Identifier: GPL-3.0-or-later
// World server: the travel vote's rule (pkp_world_travel_vote.h).
#include "world/server/pkp_world_travel_vote.h"

#include "nxrt/log.h"

namespace nxrt::games::pkp::world::server::travel_vote {
namespace {
using proto::kTag;
const char* vote_name(proto::TravelVote v) { return v == proto::TravelVote::Yes ? "yes" : v == proto::TravelVote::No ? "no" : "no answer"; }
}  // namespace

void Vote::start(uint32_t id, const std::array<bool, kVoters>& voters, const std::array<std::string, kVoters>& names, double now_s) {
    running_ = true;
    id_ = id;
    since_s_ = now_s;
    voter_ = voters;
    name_ = names;
    said_.fill(proto::TravelVote::None);
    std::string who;
    for (int i = 0; i < kVoters; ++i)
        if (voter_[i]) who += (who.empty() ? "" : ", ") + name_[i] + " (slot " + std::to_string(i) + ")";
    NXLOG_I(kTag, "travel vote %u: asks %s; %.0f s to answer (no answer counts as yes, one no cancels)", id, who.empty() ? "nobody" : who.c_str(),
            kVoteSeconds);
}

bool Vote::answer(unsigned slot, proto::TravelVote v, double now_s) {
    if (!running_ || slot >= kVoters || !voter_[slot]) return false;
    said_[slot] = v;
    NXLOG_I(kTag, "travel vote %u: %s (slot %u) says %s after %.1f s", id_, name_[slot].c_str(), slot, vote_name(v), now_s - since_s_);
    return true;
}

void Vote::drop(unsigned slot, const char* why) {
    if (!running_ || slot >= kVoters || !voter_[slot]) return;
    voter_[slot] = false;
    NXLOG_I(kTag, "travel vote %u: %s (slot %u) no longer counts (%s)", id_, name_[slot].c_str(), slot, why);
}

Outcome Vote::decide(double now_s, std::string* who) {
    if (!running_) return Outcome::Pending;
    std::string no;
    bool all_yes = true;
    for (int i = 0; i < kVoters; ++i) {
        if (!voter_[i]) continue;
        if (said_[i] == proto::TravelVote::No) no += (no.empty() ? "" : ", ") + name_[i];
        if (said_[i] != proto::TravelVote::Yes) all_yes = false;
    }
    const double t = now_s - since_s_;
    if (!no.empty()) {
        running_ = false;
        *who = no;
        NXLOG_I(kTag, "travel vote %u: refused after %.1f s: %s said no", id_, t, no.c_str());
        return Outcome::Refused;
    }
    if (all_yes || t >= kVoteSeconds) {
        running_ = false;
        std::string silent;
        for (int i = 0; i < kVoters; ++i)
            if (voter_[i] && said_[i] != proto::TravelVote::Yes) silent += (silent.empty() ? "" : ", ") + name_[i];
        NXLOG_I(kTag, "travel vote %u: passed after %.1f s (%s)", id_, t,
                all_yes ? "every player said yes" : ("no answer within the time counts as yes: " + silent).c_str());
        return Outcome::Passed;
    }
    return Outcome::Pending;
}

double Vote::left_s(double now_s) const {
    const double l = kVoteSeconds - (now_s - since_s_);
    return l > 0 ? l : 0;
}

void Vote::cancel(const char* why) {
    if (!running_) return;
    running_ = false;
    NXLOG_I(kTag, "travel vote %u: called off (%s)", id_, why);
}

}  // namespace nxrt::games::pkp::world::server::travel_vote
