// SPDX-License-Identifier: GPL-3.0-or-later
// World server: what the server's stage looks like to a client (pkp_world_entities.h).
#include "world/server/pkp_world_entities.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <mutex>
#include <string>

#include "core/pkp_guest.h"
#include "core/pkp_layout.h"
#include "nxrt/log.h"
#include "world/server/pkp_world_bodies.h"
#include "world/shared/pkp_world_anim.h"
#include "world/shared/pkp_world_players.h"
#include "world/shared/pkp_world_residents.h"

namespace nxrt::games::pkp::world::server::entities {
namespace {

using proto::kTag;
namespace L = layout;
using Key = uint32_t;   // kind << 16 | key

struct Seen {
    float pos[3] = {};
    uint16_t actor_id = 0;
    bool walking = false;
    std::vector<uint8_t> look;   // H12: detect look changes on reused slot 0
};

uint64_t g_base = 0;
std::array<std::atomic<bool>, players::kSlots> g_seated{};
std::mutex g_rep_mu;
std::array<proto::Anim, players::kSlots> g_rep{};   // g_rep_mu: each seated player's own animation state (report())
std::array<bool, players::kSlots> g_rep_air{};      // g_rep_mu
// game thread
uint64_t g_res_base_rows = 0, g_res_other_rows = 0, g_res_none_rows = 0, g_res_motion_rows = 0;   // per 10 s log window
std::map<Key, Seen> g_seen;
double g_next_s = 0, g_last_s = 0, g_time_s = 0, g_log_s = 0;
uint32_t g_seq = 0;
uint64_t g_samples = 0, g_spawns = 0, g_despawns = 0, g_skipped = 0, g_walk_changes = 0;
bool g_up = false;
// shared (g_mu)
std::mutex g_mu;
Out g_out;
std::map<Key, proto::EntitySpawn> g_alive;
proto::WorldTime g_time;
bool g_have_time = false;

double now_s() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
Key key_of(proto::EntityKind k, uint16_t key) { return (static_cast<uint32_t>(k) << 16) | key; }

uint64_t root() {
    const uint64_t r = guest::deref(g_base + L::kSaveRoot);
    return guest::ok(r, L::kCharaStatus + L::kCharaStatusStride * L::kCharaCount) ? r : 0;
}

std::string hex(const std::vector<uint8_t>& b) {
    std::string s;
    char t[4];
    for (uint8_t v : b) {
        std::snprintf(t, sizeof t, "%02x", v);
        s += t;
    }
    return s;
}

void row(::Ctx* c, std::vector<proto::EntityRow>* rows, std::map<Key, bool>* now, proto::EntityKind kind, uint16_t key, uint64_t actor, double dt,
         std::vector<proto::EntitySpawn>* spawns) {
    proto::EntityRow e;
    e.kind = kind;
    e.key = key;
    std::memcpy(e.pos, reinterpret_cast<const void*>(actor + L::kPosition), 12);
    e.heading = guest::rd<float>(actor + L::kHeading);
    e.flags = proto::kEntityVisible;
    if (kind == proto::EntityKind::Player) {   // its own client's state: the server body has no input, and acting scopes run game code on it
        std::lock_guard<std::mutex> lk(g_rep_mu);
        e.anim = g_rep[key];
        if (g_rep_air[key]) e.flags |= proto::kEntityAirborne;
    } else {
        e.anim = anim::read(c, g_base, actor, false);
        (anim::is_base(e.anim.action) ? g_res_base_rows : e.anim.action ? g_res_other_rows : g_res_none_rows) += 1;
        g_res_motion_rows += e.anim.motion != 0;
    }
    const Key k = key_of(kind, key);
    auto it = g_seen.find(k);
    if (it == g_seen.end()) {
        proto::EntitySpawn s;
        s.kind = kind;
        s.key = key;
        s.actor_id = guest::rd<uint16_t>(actor + L::kPlayerActorId);
        s.look = kind == proto::EntityKind::Player ? players::look(g_base, actor) : residents::record(g_base, key);
        ++g_spawns;
        if (g_spawns <= 80 || kind == proto::EntityKind::Player)
            NXLOG_I(kTag, "entities: spawn %s %u (actor id 0x%04x) at %.1f %.1f %.1f%s%s", proto::kind_name(kind), key, s.actor_id, e.pos[0], e.pos[1],
                    e.pos[2], s.look.empty() ? "" : ", look ", hex(s.look).c_str());
        spawns->push_back(s);
        Seen n;
        std::memcpy(n.pos, e.pos, 12);
        n.actor_id = s.actor_id;
        if (kind == proto::EntityKind::Player) n.look = s.look;
        it = g_seen.emplace(k, n).first;
    } else {
        if (kind == proto::EntityKind::Player) {
            const std::vector<uint8_t> cur_look = players::look(g_base, actor);
            if (cur_look.size() == L::kLookBytes && cur_look != it->second.look) {
                proto::EntitySpawn s;
                s.kind = kind;
                s.key = key;
                s.actor_id = guest::rd<uint16_t>(actor + L::kPlayerActorId);
                s.look = cur_look;
                it->second.look = cur_look;
                it->second.actor_id = s.actor_id;
                spawns->push_back(s);
                // #1275 (the squished body after a printer talk): the look is the server body's, which acting scopes run game code on;
                // the reported form and the body's own form name which one changed it
                NXLOG_I(kTag, "entities: re-spawn player %u (actor id 0x%04x) after look change: %s (body form %u, wanted %u; its client "
                              "reports form %u; action %u)",
                        key, s.actor_id, hex(s.look).c_str(), guest::rd<uint16_t>(actor + L::kPlayerForm),
                        guest::rd<uint16_t>(actor + L::kPlayerWantedForm), e.anim.form, anim::action(actor));
            }
        }
        const float dx = e.pos[0] - it->second.pos[0], dz = e.pos[2] - it->second.pos[2];
        const bool walking = dt > 0 && std::sqrt(dx * dx + dz * dz) / dt > kWalkUnitsPerS;
        if (walking != it->second.walking) ++g_walk_changes;
        it->second.walking = walking;
        std::memcpy(it->second.pos, e.pos, 12);
    }
    e.motion = it->second.walking ? proto::Motion::Walk : proto::Motion::Idle;
    (*now)[k] = true;
    rows->push_back(e);
}

void sample(::Ctx* c, double t) {
    const uint64_t m = players::manager(g_base);
    if (!m) return;
    const double dt = g_last_s > 0 ? t - g_last_s : 0;
    g_last_s = t;
    std::vector<proto::EntityRow> rows;
    std::vector<proto::EntitySpawn> spawns;
    std::vector<proto::EntityDespawn> despawns;
    std::map<Key, bool> now;
    for (uint64_t i = 0; i < L::kManagerKind2Count; ++i) {
        const uint64_t a = guest::deref(m + L::kManagerKind2 + 8 * i);
        if (!guest::ok(a, L::kResidentChara + 4)) continue;
        const uint32_t chara = guest::rd<uint32_t>(a + L::kResidentChara);
        if (chara >= L::kCharaCount) {
            ++g_skipped;
            continue;
        }
        row(c, &rows, &now, proto::EntityKind::Resident, static_cast<uint16_t>(chara), a, dt, &spawns);
    }
    for (unsigned s = 0; s < players::kSlots; ++s) {
        if (!g_seated[s].load(std::memory_order_acquire) || !bodies::ready(s)) continue;
        const uint64_t ch = players::in_slot(g_base, s);
        if (ch) row(c, &rows, &now, proto::EntityKind::Player, static_cast<uint16_t>(s), ch, dt, &spawns);
    }
    for (auto it = g_seen.begin(); it != g_seen.end();) {
        if (now.count(it->first)) {
            ++it;
            continue;
        }
        proto::EntityDespawn d;
        d.kind = static_cast<proto::EntityKind>(it->first >> 16);
        d.key = static_cast<uint16_t>(it->first & 0xffff);
        ++g_despawns;
        NXLOG_I(kTag, "entities: despawn %s %u (actor id 0x%04x)", proto::kind_name(d.kind), d.key, it->second.actor_id);
        despawns.push_back(d);
        it = g_seen.erase(it);
    }
    ++g_samples;
    std::lock_guard<std::mutex> lk(g_mu);
    for (const proto::EntitySpawn& s : spawns) {
        g_alive[key_of(s.kind, s.key)] = s;
        g_out.spawns.push_back(s);
    }
    for (const proto::EntityDespawn& d : despawns) {
        g_alive.erase(key_of(d.kind, d.key));
        g_out.despawns.push_back(d);
    }
    g_out.state.seq = ++g_seq;
    g_out.state.tick = static_cast<uint32_t>(g_samples);
    g_out.state.rows = std::move(rows);
    g_out.have_state = true;
}

void sample_time() {
    const uint64_t r = root();
    if (!r) return;
    proto::WorldTime t;
    t.daytime = guest::rd<float>(r + L::kDaytime);
    t.days = guest::rd<uint32_t>(r + L::kElapsedDays);
    t.weather = guest::rd<uint8_t>(r + L::kWeatherId);
    std::lock_guard<std::mutex> lk(g_mu);
    const bool changed = !g_have_time || static_cast<int>(t.daytime) != static_cast<int>(g_time.daytime) || t.days != g_time.days ||
                         t.weather != g_time.weather;
    if (!changed) return;
    if (g_have_time && t.weather != g_time.weather) NXLOG_I(kTag, "entities: weather %u -> %u", g_time.weather, t.weather);
    g_time = t;
    g_have_time = true;
    g_out.time = t;
    g_out.time_changed = true;
}

}  // namespace

void start(uint64_t base) {
    g_base = base;
    g_seen.clear();
    g_up = false;
    g_seq = 0;
    g_samples = g_spawns = g_despawns = g_skipped = g_walk_changes = 0;
    for (auto& s : g_seated) s = false;
    std::lock_guard<std::mutex> lk(g_mu);
    g_out = {};
    g_alive.clear();
    g_have_time = false;
}

void stop() { g_base = 0; }

void seat(unsigned pm_slot, bool seated) {
    if (pm_slot >= players::kSlots) return;
    g_seated[pm_slot].store(seated, std::memory_order_release);
    std::lock_guard<std::mutex> lk(g_rep_mu);
    g_rep[pm_slot] = proto::Anim{};
    g_rep_air[pm_slot] = false;
}

void game_frame(::Ctx* c, bool up) {
    if (!g_base) return;
    const double t = now_s();
    if (up != g_up) {
        g_up = up;
        NXLOG_I(kTag, "entities: stage %s; %zu entities known", up ? "up: sampling starts" : "down: every entity despawns", g_seen.size());
        if (!up) {   // an area load: everything the clients know goes
            std::lock_guard<std::mutex> lk(g_mu);
            for (const auto& [k, s] : g_seen) g_out.despawns.push_back({static_cast<proto::EntityKind>(k >> 16), static_cast<uint16_t>(k & 0xffff)});
            g_alive.clear();
            g_seen.clear();
            g_last_s = 0;
        }
    }
    if (!up) return;
    if (t >= g_next_s) {
        g_next_s = std::max(g_next_s + 1.0 / kSampleHz, t - 1.0 / kSampleHz);   // kSampleHz on average at any frame rate (30 fps gave 15/s)
        sample(c, t);
    }
    if (t >= g_time_s) {
        g_time_s = t + 1.0;
        sample_time();
    }
    if (t - g_log_s >= 10.0) {
        g_log_s = t;
        size_t walking = 0;
        for (const auto& [k, s] : g_seen) walking += s.walking;
        NXLOG_I(kTag, "entities: %llu samples, %zu alive (%zu walking), %llu spawns, %llu despawns, %llu walk/idle changes, %llu kind-2 actors "
                      "with no CharacterStatus index skipped; daytime %.1f",
                static_cast<unsigned long long>(g_samples), g_seen.size(), walking, static_cast<unsigned long long>(g_spawns),
                static_cast<unsigned long long>(g_despawns), static_cast<unsigned long long>(g_walk_changes), static_cast<unsigned long long>(g_skipped),
                g_have_time ? g_time.daytime : -1.f);
        NXLOG_I(kTag, "entities: resident rows in the last 10 s: base locomotion %llu, other actions %llu, no action %llu, with a motion index %llu",
                static_cast<unsigned long long>(g_res_base_rows), static_cast<unsigned long long>(g_res_other_rows),
                static_cast<unsigned long long>(g_res_none_rows), static_cast<unsigned long long>(g_res_motion_rows));
        g_res_base_rows = g_res_other_rows = g_res_none_rows = g_res_motion_rows = 0;
        std::lock_guard<std::mutex> lk(g_rep_mu);
        for (unsigned s = 0; s < players::kSlots; ++s)
            if (g_seated[s].load(std::memory_order_acquire))
                NXLOG_I(kTag, "entities: player %u reports form %u, motion %u, action %u%s", s, g_rep[s].form, g_rep[s].motion, g_rep[s].action,
                        g_rep_air[s] ? ", in the air" : "");
    }
}

void report(unsigned pm_slot, const proto::Anim& a, bool airborne) {
    if (pm_slot >= players::kSlots) return;
    std::lock_guard<std::mutex> lk(g_rep_mu);
    if (a.form != g_rep[pm_slot].form)
        NXLOG_I(kTag, "entities: player %u's form %u -> %u (its client's own player)", pm_slot, g_rep[pm_slot].form, a.form);
    g_rep[pm_slot] = a;
    g_rep_air[pm_slot] = airborne;
}

bool take(Out* out) {
    std::lock_guard<std::mutex> lk(g_mu);
    if (!g_out.have_state && !g_out.time_changed && g_out.spawns.empty() && g_out.despawns.empty()) return false;
    *out = std::move(g_out);
    g_out = {};
    return true;
}

void current(std::vector<proto::EntitySpawn>* spawns, proto::WorldTime* time, bool* have_time) {
    std::lock_guard<std::mutex> lk(g_mu);
    spawns->clear();
    for (const auto& [k, s] : g_alive) spawns->push_back(s);
    *time = g_time;
    *have_time = g_have_time;
}

}  // namespace nxrt::games::pkp::world::server::entities
