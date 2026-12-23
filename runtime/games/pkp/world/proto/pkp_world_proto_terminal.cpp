// SPDX-License-Identifier: GPL-3.0-or-later
// World server protocol: terminal client RawInput, Prompt, and Cue codecs (pkp_world_proto.h).
#include "world/proto/pkp_world_proto.h"

#include <cmath>

namespace nxrt::games::pkp::world::proto {
namespace {

bool fin3(const float v[3]) { return std::isfinite(v[0]) && std::isfinite(v[1]) && std::isfinite(v[2]); }

}  // namespace

std::vector<uint8_t> encode(const RawInput& m) {
    Writer w;
    w.u32(m.seq).u8(static_cast<uint8_t>(m.button)).u8(m.bar_slot).u16(m.arg);
    for (float f : m.ray_origin) w.f32(f);
    for (float f : m.ray_dir) w.f32(f);
    return std::move(w.b);
}

bool decode(const uint8_t* body, size_t n, RawInput* m, std::string* why) {
    Reader r(body, n);
    m->seq = r.u32();
    m->button = static_cast<RawButton>(r.u8());
    m->bar_slot = r.u8();
    m->arg = r.u16();
    for (float& f : m->ray_origin) f = r.f32();
    for (float& f : m->ray_dir) f = r.f32();
    if (!r.done() || !fin3(m->ray_origin) || !fin3(m->ray_dir)) {
        *why = "bad RawInput";
        return false;
    }
    return true;
}

std::vector<uint8_t> encode(const Prompt& m) {
    Writer w;
    w.u8(static_cast<uint8_t>(m.target)).u8(m.button).u16(m.target_id);
    for (int32_t c : m.cell) w.u32(static_cast<uint32_t>(c));
    w.str(m.label);
    return std::move(w.b);
}

bool decode(const uint8_t* body, size_t n, Prompt* m, std::string* why) {
    Reader r(body, n);
    m->target = static_cast<PromptTarget>(r.u8());
    m->button = r.u8();
    m->target_id = r.u16();
    for (int32_t& c : m->cell) c = static_cast<int32_t>(r.u32());
    m->label = r.str();
    if (!r.done()) {
        *why = "bad Prompt";
        return false;
    }
    return true;
}

std::vector<uint8_t> encode(const Cue& m) {
    Writer w;
    w.u8(static_cast<uint8_t>(m.kind)).u16(m.id).u16(m.actor_id);
    for (float f : m.at) w.f32(f);
    w.str(m.text);
    return std::move(w.b);
}

bool decode(const uint8_t* body, size_t n, Cue* m, std::string* why) {
    Reader r(body, n);
    m->kind = static_cast<CueKind>(r.u8());
    m->id = r.u16();
    m->actor_id = r.u16();
    for (float& f : m->at) f = r.f32();
    m->text = r.str();
    if (!r.done() || !fin3(m->at)) {
        *why = "bad Cue";
        return false;
    }
    return true;
}

const char* raw_button_name(RawButton b) {
    switch (b) {
        case RawButton::Primary: return "Primary";
        case RawButton::Secondary: return "Secondary";
        case RawButton::Interact: return "Interact";
        case RawButton::DPadUp: return "DPadUp";
        case RawButton::DPadDown: return "DPadDown";
        case RawButton::OpenBag: return "OpenBag";
        case RawButton::OpenCraft: return "OpenCraft";
        case RawButton::OpenShop: return "OpenShop";
        case RawButton::OpenClaims: return "OpenClaims";
        case RawButton::HotbarSlot: return "HotbarSlot";
        case RawButton::AbilityPrev: return "AbilityPrev";
        case RawButton::AbilityNext: return "AbilityNext";
    }
    return "?";
}

}  // namespace nxrt::games::pkp::world::proto
