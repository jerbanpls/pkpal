// SPDX-License-Identifier: GPL-3.0-or-later
// World bot: area travel (pkp_world_bot_travel.h).
#include "world/bot/pkp_world_bot_travel.h"

#include "nxrt/log.h"

namespace nxrt::games::pkp::world::bot {
namespace {
constexpr const char* kTag = "bot";
const char* vote_name(proto::TravelVote v) { return v == proto::TravelVote::Yes ? "yes" : v == proto::TravelVote::No ? "no" : "none"; }
}  // namespace

void Traveller::policy(proto::TravelVote v) {
    policy_ = v;
    NXLOG_I(kTag, "%s: travel vote policy %s", name_.c_str(), vote_name(v));
}

proto::Travel Traveller::request(uint8_t stage) const {
    proto::Travel t;
    t.type = proto::TravelType::Request;
    t.reason = proto::TravelReason::Map;
    t.filer = 1;
    t.stage = stage;
    t.w[1] = 0;  // H11: area-entrance arrival (w3=0 skips Return Home 0x4e7c40 / event 0xeb2)
    NXLOG_I(kTag, "%s: asks to travel to stage %u", name_.c_str(), stage);
    return t;
}

proto::Travel Traveller::dream_enter(uint32_t seed, uint16_t theme, uint8_t themed) const {
    proto::Travel t;
    t.type = proto::TravelType::Request;
    t.reason = proto::TravelReason::DreamEnter;
    t.filer = 1;
    t.stage = 0xb;
    t.w[3] = 1;
    t.dream_seed = seed ? seed : 1u;
    t.dream_theme = theme;
    t.dream_themed = themed ? 1 : 0;
    t.dream_scale = 1.0f;
    NXLOG_I(kTag, "%s: asks to go to Dream Island (seed 0x%08x theme %u themed %u)", name_.c_str(), t.dream_seed, t.dream_theme, t.dream_themed);
    return t;
}

proto::Travel Traveller::dream_leave() const {
    proto::Travel t;
    t.type = proto::TravelType::Request;
    t.reason = proto::TravelReason::DreamLeave;
    t.filer = 1;
    t.stage = 1;
    t.w[2] = 1;
    NXLOG_I(kTag, "%s: asks to leave Dream Island", name_.c_str());
    return t;
}

std::vector<proto::Travel> Traveller::on_message(const proto::Travel& t, double now_s, bool* began) {
    *began = false;
    NXLOG_I(kTag, "%s: travel %s for move %u (stage %u%s%s)", name_.c_str(), proto::travel_name(t.type), t.id, t.stage, t.text.empty() ? "" : ": ",
            t.text.c_str());
    std::vector<proto::Travel> out;
    switch (t.type) {
        case proto::TravelType::Ask:
            ask_ = t;
            ask_.snapshot.clear();
            vote_due_ = policy_ != proto::TravelVote::None;
            vote_at_ = now_s + kAnswerDelay;
            if (!vote_due_) NXLOG_I(kTag, "%s: does not answer move %u (policy none: the server counts it as yes after %u s)", name_.c_str(), t.id, t.wait_s);
            break;
        case proto::TravelType::Cancel:
            vote_due_ = false;
            holding_ = false;
            break;
        case proto::TravelType::Begin:
            vote_due_ = false;
            holding_ = true;
            begin_s_ = now_s;
            *began = true;
            break;
        case proto::TravelType::Go: {
            proto::Travel r = t;
            r.type = proto::TravelType::Ready;
            r.snapshot.clear();
            r.text.clear();
            NXLOG_I(kTag, "%s: Go for move %u (%zu snapshot bytes, %.1f s after Begin): Ready at once (a bot loads nothing)", name_.c_str(), t.id,
                    t.snapshot.size(), now_s - begin_s_);
            out.push_back(std::move(r));
            break;
        }
        case proto::TravelType::Done:
            holding_ = false;
            NXLOG_I(kTag, "%s: move %u done %.1f s after Begin", name_.c_str(), t.id, now_s - begin_s_);
            break;
        default: break;
    }
    return out;
}

std::vector<proto::Travel> Traveller::due(double now_s) {
    std::vector<proto::Travel> out;
    if (!vote_due_ || now_s < vote_at_) return out;
    vote_due_ = false;
    proto::Travel v = ask_;
    v.type = proto::TravelType::Vote;
    v.vote = policy_;
    v.text.clear();
    NXLOG_I(kTag, "%s: votes %s on move %u", name_.c_str(), vote_name(policy_), v.id);
    out.push_back(std::move(v));
    return out;
}

}  // namespace nxrt::games::pkp::world::bot
