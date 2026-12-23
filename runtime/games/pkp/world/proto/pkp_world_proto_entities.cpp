// SPDX-License-Identifier: GPL-3.0-or-later
// World server protocol: entity state, spawn and despawn, world time and the client's own position (pkp_world_proto.h).
#include "world/proto/pkp_world_proto.h"

#include <cmath>

namespace nxrt::games::pkp::world::proto {
namespace {

constexpr size_t kRowBytes = 27;
constexpr size_t kMaxLook = 64;

bool known(uint8_t k) {
    return k == static_cast<uint8_t>(EntityKind::Player) || k == static_cast<uint8_t>(EntityKind::Resident) || k == static_cast<uint8_t>(EntityKind::Item);
}

bool finish(const Reader& r, const char* what, std::string* why) {
    if (r.done()) return true;
    *why = std::string(what) + (r.ok ? " has bytes after its end" : " is cut short");
    return false;
}

}  // namespace

const char* kind_name(EntityKind k) {
    switch (k) {
        case EntityKind::Player: return "player";
        case EntityKind::Resident: return "resident";
        case EntityKind::Item: return "item";
    }
    return "?";
}

std::vector<uint8_t> encode(const EntityState& s) {
    Writer w;
    w.u32(s.seq).u32(s.tick).u8(s.part).u8(s.parts).u8(static_cast<uint8_t>(s.rows.size()));
    for (const EntityRow& e : s.rows) {
        w.u8(static_cast<uint8_t>(e.kind)).u16(e.key).f32(e.pos[0]).f32(e.pos[1]).f32(e.pos[2]).f32(e.heading);
        w.u8(static_cast<uint8_t>(e.motion)).u8(e.flags);
        w.u16(e.anim.form).u16(e.anim.motion).u16(e.anim.action);
    }
    return std::move(w.b);
}

bool decode(const uint8_t* body, size_t n, EntityState* s, std::string* why) {
    Reader r(body, n);
    s->seq = r.u32();
    s->tick = r.u32();
    s->part = r.u8();
    s->parts = r.u8();
    const size_t rows = r.u8();
    if (!r.ok || !r.need(rows * kRowBytes)) {
        *why = "an entity state cut short";
        return false;
    }
    s->rows.clear();
    s->rows.reserve(rows);
    for (size_t i = 0; i < rows; ++i) {
        EntityRow e;
        const uint8_t k = r.u8();
        e.kind = static_cast<EntityKind>(k);
        e.key = r.u16();
        for (float& f : e.pos) f = r.f32();
        e.heading = r.f32();
        e.motion = static_cast<Motion>(r.u8());
        e.flags = r.u8();
        e.anim.form = r.u16();
        e.anim.motion = r.u16();
        e.anim.action = r.u16();
        if (!known(k) || !std::isfinite(e.pos[0]) || !std::isfinite(e.pos[1]) || !std::isfinite(e.pos[2]) || !std::isfinite(e.heading)) {
            *why = "entity row " + std::to_string(i) + " has kind " + std::to_string(k) + " or a position that is not a number";
            return false;
        }
        s->rows.push_back(e);
    }
    return finish(r, "an entity state", why);
}

std::vector<uint8_t> encode(const EntitySpawn& s) {
    Writer w;
    w.u8(static_cast<uint8_t>(s.kind)).u16(s.key).u16(s.actor_id).u8(static_cast<uint8_t>(s.look.size()));
    w.b.insert(w.b.end(), s.look.begin(), s.look.end());
    return std::move(w.b);
}

bool decode(const uint8_t* body, size_t n, EntitySpawn* s, std::string* why) {
    Reader r(body, n);
    const uint8_t k = r.u8();
    s->kind = static_cast<EntityKind>(k);
    s->key = r.u16();
    s->actor_id = r.u16();
    const size_t look = r.u8();
    if (!r.ok || look > kMaxLook || !r.need(look) || !known(k)) {
        *why = "an entity spawn that does not parse (kind " + std::to_string(k) + ")";
        return false;
    }
    s->look.assign(body + r.o, body + r.o + look);
    r.o += look;
    return finish(r, "an entity spawn", why);
}

std::vector<uint8_t> encode(const EntityDespawn& s) {
    Writer w;
    w.u8(static_cast<uint8_t>(s.kind)).u16(s.key);
    return std::move(w.b);
}

bool decode(const uint8_t* body, size_t n, EntityDespawn* s, std::string* why) {
    Reader r(body, n);
    const uint8_t k = r.u8();
    s->kind = static_cast<EntityKind>(k);
    s->key = r.u16();
    if (r.ok && !known(k)) {
        *why = "an entity despawn of kind " + std::to_string(k);
        return false;
    }
    return finish(r, "an entity despawn", why);
}

std::vector<uint8_t> encode(const WorldTime& t) {
    Writer w;
    w.f32(t.daytime).u32(t.days).u8(t.weather);
    return std::move(w.b);
}

bool decode(const uint8_t* body, size_t n, WorldTime* t, std::string* why) {
    Reader r(body, n);
    t->daytime = r.f32();
    t->days = r.u32();
    t->weather = r.u8();
    if (r.ok && !(t->daytime >= 0 && t->daytime < 86400.5f)) {
        *why = "a world time with daytime " + std::to_string(t->daytime);
        return false;
    }
    return finish(r, "a world time", why);
}

std::vector<uint8_t> encode(const Position& p) {
    Writer w;
    w.u32(p.seq).f32(p.pos[0]).f32(p.pos[1]).f32(p.pos[2]).f32(p.heading).u8(p.flags);
    w.u16(p.anim.form).u16(p.anim.motion).u16(p.anim.action);
    if (p.flags & kPosHasRay) {
        w.f32(p.cam_pos[0]).f32(p.cam_pos[1]).f32(p.cam_pos[2]);
        w.f32(p.cam_dir[0]).f32(p.cam_dir[1]).f32(p.cam_dir[2]);
    }
    return std::move(w.b);
}

bool decode(const uint8_t* body, size_t n, Position* p, std::string* why) {
    Reader r(body, n);
    p->seq = r.u32();
    for (float& f : p->pos) f = r.f32();
    p->heading = r.f32();
    p->flags = r.u8();
    p->anim.form = r.u16();
    p->anim.motion = r.u16();
    p->anim.action = r.u16();
    if (p->flags & kPosHasRay) {
        for (float& f : p->cam_pos) f = r.f32();
        for (float& f : p->cam_dir) f = r.f32();
    }
    if (r.ok && !(std::isfinite(p->pos[0]) && std::isfinite(p->pos[1]) && std::isfinite(p->pos[2]) && std::isfinite(p->heading))) {
        *why = "a position that is not a number";
        return false;
    }
    return finish(r, "a position", why);
}

std::vector<uint8_t> encode(const Place& p) {
    Writer w;
    w.u8(p.has ? 1 : 0).f32(p.pos[0]).f32(p.pos[1]).f32(p.pos[2]).f32(p.heading);
    return std::move(w.b);
}

bool decode(const uint8_t* body, size_t n, Place* p, std::string* why) {
    Reader r(body, n);
    p->has = r.u8() != 0;
    for (float& f : p->pos) f = r.f32();
    p->heading = r.f32();
    if (r.ok && !(std::isfinite(p->pos[0]) && std::isfinite(p->pos[1]) && std::isfinite(p->pos[2]) && std::isfinite(p->heading))) {
        *why = "a place that is not a number";
        return false;
    }
    return finish(r, "a place", why);
}

}  // namespace nxrt::games::pkp::world::proto
