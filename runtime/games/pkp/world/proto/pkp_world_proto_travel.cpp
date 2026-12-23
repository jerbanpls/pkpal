// SPDX-License-Identifier: GPL-3.0-or-later
// World server protocol: area travel (pkp_world_proto.h, P7).
#include "world/proto/pkp_world_proto.h"

namespace nxrt::games::pkp::world::proto {
namespace {
constexpr uint32_t kMaxSnapshot = 64u << 20;
}  // namespace

std::vector<uint8_t> encode(const Travel& t) {
    Writer w;
    w.u32(t.id).u8(static_cast<uint8_t>(t.type)).u8(static_cast<uint8_t>(t.reason)).u8(t.requester).u8(t.filer).u8(t.stage).u32(t.index);
    for (uint32_t v : t.w) w.u32(v);
    w.u8(static_cast<uint8_t>(t.vote)).u16(t.wait_s).str(t.text);
    w.u32(t.dream_seed).u16(t.dream_theme).u8(t.dream_themed).u16(t.dream_param).f32(t.dream_scale).u8(t.dream_return_stage);
    w.u32(static_cast<uint32_t>(t.snapshot.size()));
    w.bytes(t.snapshot.data(), t.snapshot.size());
    return std::move(w.b);
}

bool decode(const uint8_t* body, size_t n, Travel* t, std::string* why) {
    Reader r(body, n);
    t->id = r.u32();
    const uint8_t type = r.u8(), reason = r.u8();
    t->requester = r.u8();
    t->filer = r.u8();
    t->stage = r.u8();
    t->index = r.u32();
    for (uint32_t& v : t->w) v = r.u32();
    const uint8_t vote = r.u8();
    t->wait_s = r.u16();
    t->text = r.str();
    t->dream_seed = r.u32();
    t->dream_theme = r.u16();
    t->dream_themed = r.u8();
    t->dream_param = r.u16();
    t->dream_scale = r.f32();
    t->dream_return_stage = r.u8();
    const uint32_t len = r.u32();
    if (!r.ok || type < 1 || type > 8 || reason < 1 || reason > 6 || vote > 2 || (t->filer != 1 && t->filer != 2) || len > kMaxSnapshot ||
        !r.need(len)) {
        *why = "a travel message that does not parse (type " + std::to_string(type) + ")";
        return false;
    }
    t->snapshot.assign(body + r.o, body + r.o + len);
    r.o += len;
    if (!r.done()) {
        *why = std::to_string(n - r.o) + " bytes after a travel message";
        return false;
    }
    t->type = static_cast<TravelType>(type);
    t->reason = static_cast<TravelReason>(reason);
    t->vote = static_cast<TravelVote>(vote);
    return true;
}

const char* travel_name(TravelType t) {
    switch (t) {
        case TravelType::Request: return "request";
        case TravelType::Ask: return "ask";
        case TravelType::Vote: return "vote";
        case TravelType::Cancel: return "cancel";
        case TravelType::Begin: return "begin";
        case TravelType::Go: return "go";
        case TravelType::Ready: return "ready";
        case TravelType::Done: return "done";
    }
    return "?";
}

const char* reason_name(TravelReason r) {
    switch (r) {
        case TravelReason::Map: return "map";
        case TravelReason::Gate: return "gate";
        case TravelReason::Story: return "story";
        case TravelReason::Console: return "console";
        case TravelReason::DreamEnter: return "dream-enter";
        case TravelReason::DreamLeave: return "dream-leave";
    }
    return "?";
}

}  // namespace nxrt::games::pkp::world::proto
