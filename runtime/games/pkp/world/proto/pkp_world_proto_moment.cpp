// SPDX-License-Identifier: GPL-3.0-or-later
// World server protocol: Moment (H16, kind 31).
#include "world/proto/pkp_world_proto.h"

namespace nxrt::games::pkp::world::proto {

const char* moment_type_name(MomentType t) {
    switch (t) {
        case MomentType::DexRegistered: return "DexRegistered";
        case MomentType::RecipeLearned: return "RecipeLearned";
        case MomentType::HabitatFound: return "HabitatFound";
    }
    return "Moment(?)";
}

std::vector<uint8_t> encode(const Moment& m) {
    Writer w;
    w.u8(static_cast<uint8_t>(m.type))
        .u32(m.seq)
        .u32(m.a)
        .u32(m.b)
        .u32(m.c)
        .u32(m.d)
        .u32(m.e);
    return std::move(w.b);
}

bool decode(const uint8_t* body, size_t n, Moment* m, std::string* why) {
    Reader r(body, n);
    const uint8_t ty = r.u8();
    if (ty != static_cast<uint8_t>(MomentType::DexRegistered) &&
        ty != static_cast<uint8_t>(MomentType::RecipeLearned) &&
        ty != static_cast<uint8_t>(MomentType::HabitatFound)) {
        *why = "Moment has unknown type " + std::to_string(ty);
        return false;
    }
    m->type = static_cast<MomentType>(ty);
    m->seq = r.u32();
    m->a = r.u32();
    m->b = r.u32();
    m->c = r.u32();
    m->d = r.u32();
    m->e = r.u32();
    if (!r.done()) {
        *why = "Moment of " + std::to_string(n) + " bytes does not parse";
        return false;
    }
    return true;
}

}  // namespace nxrt::games::pkp::world::proto
