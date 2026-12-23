// SPDX-License-Identifier: GPL-3.0-or-later
// World server protocol: the shared game data's field deltas and the player's own data (pkp_world_proto.h, P6a).
#include "world/proto/pkp_world_proto.h"

namespace nxrt::games::pkp::world::proto {
namespace {

constexpr size_t kRunHead = 8;
constexpr size_t kFriendRow = 2 + kFriendBytes;

bool finish(const Reader& r, const char* what, std::string* why) {
    if (r.done()) return true;
    *why = std::string(what) + (r.ok ? " has bytes after its end" : " is cut short");
    return false;
}

}  // namespace

std::vector<uint8_t> encode(const FieldDelta& d) {
    Writer w;
    w.u32(d.seq).u8(d.flags).u16(static_cast<uint16_t>(d.runs.size()));
    for (const FieldRun& r : d.runs) w.u32(r.at).u32(static_cast<uint32_t>(r.bytes.size())).bytes(r.bytes.data(), r.bytes.size());
    return std::move(w.b);
}

bool decode(const uint8_t* body, size_t n, FieldDelta* d, std::string* why) {
    Reader r(body, n);
    d->seq = r.u32();
    d->flags = r.u8();
    const size_t k = r.u16();
    if (!r.ok || !r.need(k * kRunHead)) {
        *why = "a field delta cut short";
        return false;
    }
    d->runs.assign(k, FieldRun{});
    for (FieldRun& f : d->runs) {
        f.at = r.u32();
        const size_t len = r.u32();
        if (!r.need(len)) break;
        f.bytes.resize(len);
        r.bytes(f.bytes.data(), len);
    }
    return finish(r, "a field delta", why);
}

std::vector<uint8_t> encode(const PlayerData& p) {
    Writer w;
    w.u16(static_cast<uint16_t>(p.claimed.size()));
    for (uint16_t id : p.claimed) w.u16(id);
    w.u16(static_cast<uint16_t>(p.friends.size()));
    for (const FriendRow& f : p.friends) w.u16(f.chara).bytes(f.bytes, kFriendBytes);
    w.u16(static_cast<uint16_t>(p.stamp.size()));
    if (!p.stamp.empty()) w.bytes(p.stamp.data(), p.stamp.size());
    return std::move(w.b);
}

bool decode(const uint8_t* body, size_t n, PlayerData* p, std::string* why) {
    Reader r(body, n);
    const size_t k = r.u16();
    if (!r.ok || !r.need(k * 2)) {
        *why = "player data cut short (claims)";
        return false;
    }
    p->claimed.resize(k);
    for (uint16_t& id : p->claimed) id = r.u16();
    const size_t f = r.u16();
    if (!r.ok || !r.need(f * kFriendRow)) {
        *why = "player data cut short (friendships)";
        return false;
    }
    p->friends.assign(f, FriendRow{});
    for (FriendRow& row : p->friends) {
        row.chara = r.u16();
        r.bytes(row.bytes, kFriendBytes);
    }
    const size_t s = r.u16();
    if (!r.ok || s > kMaxStampBytes || !r.need(s)) {
        *why = "player data cut short (stamp card, " + std::to_string(s) + " bytes)";
        return false;
    }
    p->stamp.resize(s);
    if (s) r.bytes(p->stamp.data(), s);
    return finish(r, "player data", why);
}

}  // namespace nxrt::games::pkp::world::proto
