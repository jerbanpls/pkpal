// SPDX-License-Identifier: GPL-3.0-or-later
// World server protocol: Photo (H15, kind 30).
#include "world/proto/pkp_world_proto.h"

namespace nxrt::games::pkp::world::proto {

const char* photo_type_name(PhotoType t) {
    switch (t) {
        case PhotoType::TookSubject: return "TookSubject";
        case PhotoType::PlaceSlot: return "PlaceSlot";
    }
    return "Photo(?)";
}

std::vector<uint8_t> encode(const Photo& p) {
    Writer w;
    w.u8(static_cast<uint8_t>(p.type))
        .u8(p.stage)
        .u32(p.seq)
        .u16(p.subject_or_slot)
        .u32(static_cast<uint32_t>(p.image.size()));
    if (!p.image.empty()) w.bytes(p.image.data(), p.image.size());
    return std::move(w.b);
}

bool decode(const uint8_t* body, size_t n, Photo* p, std::string* why) {
    Reader r(body, n);
    const uint8_t ty = r.u8();
    if (ty != static_cast<uint8_t>(PhotoType::TookSubject) && ty != static_cast<uint8_t>(PhotoType::PlaceSlot)) {
        *why = "Photo has unknown type " + std::to_string(ty);
        return false;
    }
    p->type = static_cast<PhotoType>(ty);
    p->stage = r.u8();
    p->seq = r.u32();
    p->subject_or_slot = r.u16();
    const uint32_t img_len = r.u32();
    if (img_len > kPhotoSlotMaxBytes) {
        *why = "Photo image size " + std::to_string(img_len) + " exceeds max " + std::to_string(kPhotoSlotMaxBytes);
        return false;
    }
    p->image.resize(img_len);
    if (img_len) r.bytes(p->image.data(), img_len);
    if (!r.done()) {
        *why = "Photo of " + std::to_string(n) + " bytes does not parse";
        return false;
    }
    return true;
}

}  // namespace nxrt::games::pkp::world::proto
