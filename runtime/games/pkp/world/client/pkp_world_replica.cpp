// SPDX-License-Identifier: GPL-3.0-or-later
// World client: the server's stage on this client (pkp_world_replica.h).
#include "world/client/pkp_world_replica.h"

#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <deque>
#include <map>
#include <mutex>
#include <string>
#include <vector>

#include "core/pkp_guest.h"
#include "core/pkp_layout.h"
#include "nxrt/log.h"
#include "world/client/pkp_world_remote_anim.h"
#include "world/shared/pkp_world_anim.h"
#include "world/shared/pkp_world_players.h"
#include "world/shared/pkp_world_residents.h"

namespace nxrt::games::pkp::world::client::replica {
namespace {

using proto::kTag;
namespace L = layout;
constexpr size_t kKeep = 8;                 // samples kept per entity
constexpr double kStaleSeconds = 3.0;       // no state for this long: the entity is held where it was (logged once)
constexpr double kLogSeconds = 10.0;
constexpr float kPi = 3.14159265f;

struct Sample {
    double t = 0;
    float pos[3] = {};
    float heading = 0;
    proto::Motion motion = proto::Motion::Idle;
    proto::Anim anim;
};
struct Ent {
    proto::EntityKind kind = proto::EntityKind::Resident;
    uint16_t key = 0, actor_id = 0;
    std::vector<uint8_t> look;
    std::deque<Sample> s;
    bool spawned = false;   // a spawn came (a state alone also makes the entry, counted as unspawned)
};
struct Pose {
    proto::EntityKind kind;
    uint16_t key;
    float pos[3];
    float heading;
    bool have;
    proto::Anim anim;   // of the older sample around the pose's time (the pose and its animation keep the same delay)
};

constexpr double kSpawnRetrySeconds = 5.0;   // a refused spawn is tried again after this, kSpawnTries times in all
constexpr int kSpawnTries = 3;
constexpr double kLocalOnlySeconds = 10.0;   // a local resident the server has not had for this long is removed

uint64_t g_base = 0;
std::mutex g_mu;
std::map<uint32_t, Ent> g_ents;          // (kind << 16 | key)
std::map<uint16_t, std::vector<uint8_t>> g_records;   // resident chara -> the server's record (its spawn)
std::vector<uint16_t> g_despawn_q;                    // residents the server despawned, for the game thread
bool g_time_new = false;
bool g_held = false;   // P7: an area travel runs (Begin .. Done): nothing is driven, local residents are not removed
proto::WorldTime g_time;
float g_own[3] = {}, g_own_head = 0;
bool g_own_ok = false, g_own_air = false;
proto::Anim g_own_anim;                  // g_mu
constexpr double kLateRowSeconds = 2.0;  // rows for a despawned player that come this soon after its despawn are dropped
std::map<uint32_t, double> g_despawned_s;   // g_mu: player entity id -> when its despawn came
uint64_t g_rx_late_rows = 0;                // g_mu
// main-thread counters (g_mu)
uint64_t g_rx_states = 0, g_rx_rows = 0, g_rx_spawns = 0, g_rx_despawns = 0, g_rx_times = 0, g_rx_unspawned_rows = 0;
// game thread
std::map<uint16_t, uint64_t> g_by_chara;  // chara -> local actor
double g_bind_s = 0, g_log_s = 0;
uint64_t g_frames = 0, g_driven = 0, g_missing = 0, g_time_writes = 0, g_weather_writes = 0, g_player_spawns = 0, g_player_removes = 0;
std::array<bool, players::kSlots> g_made{};    // PM slots holding a remote player we made
std::array<int, players::kSlots> g_made_key{};
std::array<std::vector<uint8_t>, players::kSlots> g_made_look{};
float g_last_pos[players::kSlots][3] = {};       // the position each remote body got last frame (its step)
std::map<uint16_t, std::array<float, 3>> g_res_last_pos;  // resident chara -> last frame pos (its movement step)
uint64_t g_player_frames = 0, g_player_moving_frames = 0;
constexpr float kMaxStep = 100.0f;               // per frame; more is a teleport, not a stride (a run is ~8 units a frame at 60)
bool g_first_drive = false, g_up = false;
std::map<uint16_t, bool> g_missing_logged;
proto::Anim g_own_logged;        // the own player's state last frame (its form-change line)
uint64_t g_stale_players = 0;
struct SpawnTry {
    int tries = 0;
    double next_s = 0;
};
std::map<uint16_t, SpawnTry> g_spawn_try;
std::map<uint16_t, double> g_local_only_since;   // local resident chara -> when it was first seen with no server entity
uint64_t g_res_spawned = 0, g_res_spawn_refused = 0, g_res_removed = 0, g_res_local_removed = 0;

double now_s() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
uint32_t id_of(proto::EntityKind k, uint16_t key) { return (static_cast<uint32_t>(k) << 16) | key; }

float lerp_angle(float a, float b, float f) {
    float d = std::fmod(b - a, 2 * kPi);
    if (d > kPi) d -= 2 * kPi;
    if (d < -kPi) d += 2 * kPi;
    return a + d * f;
}

// Where the entity was kDelaySeconds ago (the newest when nothing is older).
bool pose_at(const Ent& e, double t, Pose* p) {
    p->kind = e.kind;
    p->key = e.key;
    p->have = !e.s.empty();
    if (!p->have) return false;
    const Sample* a = &e.s.front();
    const Sample* b = &e.s.back();
    if (t >= b->t) {
        std::memcpy(p->pos, b->pos, sizeof p->pos);
        p->heading = b->heading;
        p->anim = b->anim;
        return true;
    }
    for (size_t i = 1; i < e.s.size(); ++i)
        if (e.s[i].t >= t) {
            a = &e.s[i - 1];
            b = &e.s[i];
            break;
        }
    if (t <= a->t || b->t <= a->t) {
        std::memcpy(p->pos, a->pos, sizeof p->pos);
        p->heading = a->heading;
        p->anim = a->anim;
        return true;
    }
    const float f = static_cast<float>((t - a->t) / (b->t - a->t));
    for (int k = 0; k < 3; ++k) p->pos[k] = a->pos[k] + (b->pos[k] - a->pos[k]) * f;
    p->heading = lerp_angle(a->heading, b->heading, f);
    p->anim = a->anim;
    return true;
}

uint64_t root() {
    const uint64_t r = guest::deref(g_base + L::kSaveRoot);
    return guest::ok(r, L::kCharaStatus + L::kCharaStatusStride * L::kCharaCount) ? r : 0;
}

void bind_residents() {
    g_by_chara.clear();
    const uint64_t m = players::manager(g_base);
    if (!m) return;
    for (uint64_t i = 0; i < L::kManagerKind2Count; ++i) {
        const uint64_t a = guest::deref(m + L::kManagerKind2 + 8 * i);
        if (!guest::ok(a, L::kResidentChara + 4)) continue;
        const uint32_t chara = guest::rd<uint32_t>(a + L::kResidentChara);
        if (chara < L::kCharaCount) g_by_chara[static_cast<uint16_t>(chara)] = a;
    }
}

void set_resident(::Ctx* c, uint64_t a, const float pos[3], float heading) {
    const uint64_t sp = guest::scratch(c, 0x200), p = sp + 0x40;
    std::memcpy(reinterpret_cast<void*>(p), pos, 12);
    guest::wr<float>(p + 12, 1.f);
    const uint64_t vt = guest::rd<uint64_t>(a);
    guest::call(c, guest::rd<uint64_t>(vt + L::kActorSetPosition), a, p, 1, 0, 0, sp);
    guest::call_nf<1, 1>(c, guest::rd<uint64_t>(vt + L::kActorSetHeading), {a}, {heading}, nullptr, sp);
}

void apply_time(::Ctx* c, const proto::WorldTime& t) {
    const uint64_t r = root();
    const uint64_t env = guest::deref(g_base + L::kEnvironment);
    if (!r || !guest::ok(env, L::kEnvClock + 0x50)) return;
    const float was = guest::rd<float>(r + L::kDaytime);
    const uint8_t zone0 = guest::rd<uint8_t>(env + L::kEnvClock + 0x4c);
    guest::wr<float>(r + L::kDaytime, t.daytime);
    guest::wr<uint32_t>(r + L::kElapsedDays, t.days);
    guest::call(c, g_base + L::kZoneUpdate, env + L::kEnvClock, 0, 0, 0, 0, guest::scratch(c));
    const uint8_t zone1 = guest::rd<uint8_t>(env + L::kEnvClock + 0x4c);
    ++g_time_writes;
    if (g_time_writes <= 3 || zone0 != zone1 || std::fabs(was - t.daytime) > 60.f)
        NXLOG_I(kTag, "replica: daytime %.1f -> %.1f (%02d:%02d), day %u, time zone %u -> %u (write %llu)", was, t.daytime,
                static_cast<int>(t.daytime) / 3600, static_cast<int>(t.daytime) / 60 % 60, t.days, zone0, zone1,
                static_cast<unsigned long long>(g_time_writes));
    const uint8_t w0 = guest::rd<uint8_t>(r + L::kWeatherId);
    if (w0 != t.weather) {
        guest::call_nf<3, 2>(c, g_base + L::kSetWeather, {env + L::kEnvWeather, t.weather, 1}, {0.f, -1.f}, nullptr, guest::scratch(c));
        ++g_weather_writes;
        NXLOG_I(kTag, "replica: weather %u -> %u (now %u)", w0, t.weather, guest::rd<uint8_t>(r + L::kWeatherId));
    }
}

// PM slot for another player's member index k on this client (member: own; own sits in PM slot 0): -1 for the own player.
int pm_slot_for(int k, int member) {
    if (k == member) return -1;
    if (k == 0) return member > 0 ? member : -1;
    return k;
}

void drive_players(::Ctx* c, const std::vector<Pose>& poses, const std::map<uint16_t, std::vector<uint8_t>>& looks, int member, double t) {
    std::array<bool, players::kSlots> want{};
    for (const Pose& p : poses) {
        if (p.kind != proto::EntityKind::Player || !p.have) continue;
        const int slot = pm_slot_for(p.key, member);
        if (slot < 1 || slot >= static_cast<int>(players::kSlots)) continue;
        want[slot] = true;
        uint64_t ch = players::in_slot(g_base, static_cast<unsigned>(slot));
        auto lit = looks.find(p.key);
        const std::vector<uint8_t> look = lit != looks.end() ? lit->second : std::vector<uint8_t>{};
        if (!ch) {
            if (g_made[slot]) NXLOG_I(kTag, "replica: player %u's body in PM slot %d is gone (an area load): made again", p.key, slot);
            const float at[4] = {p.pos[0], p.pos[1], p.pos[2], 1.f};
            ch = players::spawn_remote(c, g_base, static_cast<unsigned>(slot), p.key, at, look);
            if (!ch) continue;
            ++g_player_spawns;
            g_made[slot] = true;
            g_made_key[slot] = p.key;
            g_made_look[slot] = look;
            std::memcpy(g_last_pos[slot], p.pos, sizeof p.pos);
            NXLOG_I(kTag, "replica: player member %u shown in PM slot %d (actor id 0x%04x) at %.1f %.1f %.1f, %s", p.key, slot,
                    guest::rd<uint16_t>(ch + L::kPlayerActorId), p.pos[0], p.pos[1], p.pos[2],
                    look.size() == L::kLookBytes ? "with its look from the server" : "random look (no look from the server)");
        } else if (look.size() == L::kLookBytes && look != g_made_look[slot]) {   // another player in the same slot (a leave and a join at once)
            const bool ok = players::set_look(c, g_base, ch, look);
            g_made_look[slot] = look;
            g_made_key[slot] = p.key;
            NXLOG_I(kTag, "replica: player member %u's body in PM slot %d got its look from the server %s", p.key, slot, ok ? "" : "(NOT applied)");
        }
        // The step (this frame's displacement) feeds the body's physics step; the pose comes from remote_anim (a remote body has no
        // input, so its own movement update picks idle whatever the step is: G0.1-RUNTIME).
        float step[3] = {p.pos[0] - g_last_pos[slot][0], p.pos[1] - g_last_pos[slot][1], p.pos[2] - g_last_pos[slot][2]};
        if (step[0] * step[0] + step[2] * step[2] > kMaxStep * kMaxStep) step[0] = step[1] = step[2] = 0;   // a jump in place: no stride
        players::set_transform(c, g_base, ch, p.pos, p.heading);
        players::set_step(c, g_base, ch, step);
        remote_anim::player(c, static_cast<unsigned>(slot), p.key, ch, p.anim, t);
        std::memcpy(g_last_pos[slot], p.pos, sizeof p.pos);
        if (step[0] != 0 || step[2] != 0) ++g_player_moving_frames;
        ++g_player_frames;
    }
    for (unsigned s = 1; s < players::kSlots; ++s) {
        if (!g_made[s] || want[s]) continue;
        remote_anim::removed(c, s);
        players::remove(c, g_base, s);
        g_made[s] = false;
        g_made_look[s].clear();
        ++g_player_removes;
        NXLOG_I(kTag, "replica: player member %d's body (PM slot %u) removed: the server no longer has it", g_made_key[s], s);
    }
}

// A resident the server streams with no actor here (it spawned after this client's snapshot): made through the game's spawn path from
// the server's record, then driven like the others. A refusal is logged and tried again kSpawnTries times.
uint64_t spawn_missing(::Ctx* c, uint16_t chara, double t) {
    SpawnTry& st = g_spawn_try[chara];
    if (st.tries >= kSpawnTries || t < st.next_s) return 0;
    std::vector<uint8_t> rec;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        auto it = g_records.find(chara);
        if (it != g_records.end()) rec = it->second;
    }
    if (rec.size() != residents::kRecordBytes) {
        if (st.tries == 0) NXLOG_I(kTag, "replica: resident %u has no actor here and no record from the server (%zu bytes): not spawned", chara, rec.size());
        st.tries = kSpawnTries;
        return 0;
    }
    ++st.tries;
    st.next_s = t + kSpawnRetrySeconds;
    float pos[3], head;
    std::memcpy(pos, rec.data() + 0x10, 12);
    std::memcpy(&head, rec.data() + 0x20, 4);
    std::string why;
    const uint64_t a = residents::spawn(c, g_base, chara, rec, &why);
    if (!a) {
        ++g_res_spawn_refused;
        NXLOG_W(kTag, "replica: resident %u (data id %u) not spawned here, try %d/%d: %s", chara, rec[0x24] | (rec[0x25] << 8), st.tries, kSpawnTries,
                why.c_str());
        return 0;
    }
    ++g_res_spawned;
    g_by_chara[chara] = a;
    NXLOG_I(kTag, "replica: resident %u (data id %u, AIState kind %u) spawned on this client through the game's spawn path: actor 0x%04x at %.1f %.1f "
                  "%.1f heading %.2f (try %d)",
            chara, rec[0x24] | (rec[0x25] << 8), rec[0x30], guest::rd<uint16_t>(a + L::kPlayerActorId), pos[0], pos[1], pos[2], head, st.tries);
    return a;
}

// The server's despawns, on the game thread: each resident's actor removed through the game's removal.
void apply_despawns(::Ctx* c) {
    std::vector<uint16_t> q;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        q.swap(g_despawn_q);
    }
    for (uint16_t chara : q) {
        g_spawn_try.erase(chara);
        g_by_chara.erase(chara);
        g_res_last_pos.erase(chara);
        const uint64_t a = residents::actor_of(g_base, chara);
        if (!a) {
            NXLOG_I(kTag, "replica: despawn of resident %u: no actor here (nothing to remove)", chara);
            continue;
        }
        std::string why;
        const uint16_t id = guest::rd<uint16_t>(a + L::kPlayerActorId);
        if (residents::remove(c, g_base, a, &why)) {
            ++g_res_removed;
            NXLOG_I(kTag, "replica: resident %u (actor 0x%04x) removed: the server despawned it (%s)", chara, id,
                    residents::actor_of(g_base, chara) ? "STILL ALIVE after the game's removal" : "gone");
        } else {
            NXLOG_W(kTag, "replica: resident %u (actor 0x%04x) not removed: %s", chara, id, why.c_str());
        }
    }
}

// Local residents the server does not have (the client's own load made them, or a despawn came before they were bound): removed once
// the server has gone kLocalOnlySeconds without them, so no actor of this client's own lives on with nothing driving it.
void remove_local_only(::Ctx* c, const std::vector<Pose>& poses, double t) {
    for (auto it = g_by_chara.begin(); it != g_by_chara.end();) {
        bool streamed = false;
        for (const Pose& p : poses) streamed |= p.kind == proto::EntityKind::Resident && p.key == it->first;
        if (streamed) {
            g_local_only_since.erase(it->first);
            ++it;
            continue;
        }
        auto [s, fresh] = g_local_only_since.try_emplace(it->first, t);
        if (fresh) NXLOG_I(kTag, "replica: local resident %u is not in the server's world (removed after %.0f s unless the server sends it)", it->first,
                           kLocalOnlySeconds);
        if (t - s->second < kLocalOnlySeconds) {
            ++it;
            continue;
        }
        std::string why;
        const uint16_t chara = it->first;
        const uint64_t a = it->second;
        const uint16_t id = guest::ok(a, L::kPlayerActorId + 2) ? guest::rd<uint16_t>(a + L::kPlayerActorId) : 0;
        g_local_only_since.erase(chara);
        it = g_by_chara.erase(it);
        if (residents::remove(c, g_base, a, &why)) {
            ++g_res_local_removed;
            NXLOG_I(kTag, "replica: local resident %u (actor 0x%04x) removed: the server has not had it for %.0f s", chara, id, kLocalOnlySeconds);
        } else {
            NXLOG_W(kTag, "replica: local resident %u (actor 0x%04x) not removed: %s", chara, id, why.c_str());
        }
    }
}

}  // namespace

void start(uint64_t base) {
    g_base = base;
    remote_anim::start(base);
    std::lock_guard<std::mutex> lk(g_mu);
    g_despawned_s.clear();
    g_ents.clear();
    g_records.clear();
    g_despawn_q.clear();
    g_time_new = g_own_ok = g_held = false;
    g_made.fill(false);
    g_by_chara.clear();
    g_res_last_pos.clear();
    g_spawn_try.clear();
    g_local_only_since.clear();
}

void stop() { g_base = 0; }

void on_spawn(const proto::EntitySpawn& s) {
    std::lock_guard<std::mutex> lk(g_mu);
    Ent& e = g_ents[id_of(s.kind, s.key)];
    e.kind = s.kind;
    e.key = s.key;
    e.actor_id = s.actor_id;
    e.look = s.look;
    e.spawned = true;
    g_despawned_s.erase(id_of(s.kind, s.key));
    if (s.kind == proto::EntityKind::Resident) g_records[s.key] = s.look;
    if (++g_rx_spawns <= 100 || s.kind == proto::EntityKind::Player)
        NXLOG_I(kTag, "replica: spawn %s %u (server actor id 0x%04x, look %zu bytes)", proto::kind_name(s.kind), s.key, s.actor_id, s.look.size());
}

void on_despawn(const proto::EntityDespawn& d) {
    std::lock_guard<std::mutex> lk(g_mu);
    ++g_rx_despawns;
    NXLOG_I(kTag, "replica: despawn %s %u (%s)", proto::kind_name(d.kind), d.key, g_ents.count(id_of(d.kind, d.key)) ? "known" : "UNKNOWN");
    g_ents.erase(id_of(d.kind, d.key));
    if (d.kind == proto::EntityKind::Player) g_despawned_s[id_of(d.kind, d.key)] = now_s();
    if (d.kind == proto::EntityKind::Resident) {
        g_records.erase(d.key);
        g_despawn_q.push_back(d.key);
    }
}

void on_state(const proto::EntityState& st, double now) {
    std::lock_guard<std::mutex> lk(g_mu);
    if (++g_rx_states == 1) NXLOG_I(kTag, "replica: first entity state: seq %u, part %u/%u, %zu rows", st.seq, st.part + 1u, st.parts, st.rows.size());
    for (const proto::EntityRow& r : st.rows) {
        ++g_rx_rows;
        // A row for a player after its despawn (reliable and unreliable are not ordered against each other): it made the entry again and
        // the body was driven at its last spot forever (#1275's husk).
        if (r.kind == proto::EntityKind::Player && !g_ents.count(id_of(r.kind, r.key))) {
            const auto ds = g_despawned_s.find(id_of(r.kind, r.key));
            if (ds != g_despawned_s.end() && now - ds->second < kLateRowSeconds) {
                if (++g_rx_late_rows <= 20 || g_rx_late_rows % 200 == 0)
                    NXLOG_I(kTag, "replica: row for player %u %.2f s after its despawn dropped (a late unreliable row; %llu so far)", r.key, now - ds->second,
                            static_cast<unsigned long long>(g_rx_late_rows));
                continue;
            }
        }
        Ent& e = g_ents[id_of(r.kind, r.key)];
        if (!e.spawned) {
            e.kind = r.kind;
            e.key = r.key;
            if (++g_rx_unspawned_rows <= 5) NXLOG_I(kTag, "replica: state for %s %u before its spawn (kept)", proto::kind_name(r.kind), r.key);
        }
        Sample s;
        s.t = now;
        std::memcpy(s.pos, r.pos, sizeof s.pos);
        s.heading = r.heading;
        s.motion = r.motion;
        s.anim = r.anim;
        e.s.push_back(s);
        while (e.s.size() > kKeep) e.s.pop_front();
    }
}

void on_travel(bool held) {
    std::lock_guard<std::mutex> lk(g_mu);
    if (held) {
        NXLOG_I(kTag, "replica: area travel: %zu entities and %zu resident records of the old area dropped; nothing is driven until the new "
                      "area's stream starts", g_ents.size(), g_records.size());
        g_ents.clear();
        g_records.clear();
        g_despawn_q.clear();
    } else {
        NXLOG_I(kTag, "replica: area travel over: the new area's stream drives again (%zu entities in)", g_ents.size());
    }
    g_held = held;
}

void on_time(const proto::WorldTime& t) {
    std::lock_guard<std::mutex> lk(g_mu);
    ++g_rx_times;
    g_time = t;
    g_time_new = true;
}

bool own_position(float pos[3], float* heading, bool* airborne, proto::Anim* anim) {
    std::lock_guard<std::mutex> lk(g_mu);
    if (!g_own_ok) return false;
    std::memcpy(pos, g_own, sizeof g_own);
    *heading = g_own_head;
    *airborne = g_own_air;
    *anim = g_own_anim;
    return true;
}

void game_frame(::Ctx* c, bool up, bool logic_off, int member) {
    if (!g_base) return;
    const double t = now_s();
    if (up != g_up) {
        g_up = up;
        g_by_chara.clear();
        g_res_last_pos.clear();
        g_bind_s = 0;
        g_spawn_try.clear();
        g_local_only_since.clear();
        if (!up) {
            g_made.fill(false);   // an area load wipes PM slots 1..3 and every resident
            remote_anim::area_load();
            std::lock_guard<std::mutex> lk(g_mu);
            g_own_ok = false;
            g_despawn_q.clear();
        }
    }
    if (!up) return;
    if (const uint64_t own = players::in_slot(g_base, 0)) {
        float p[4];
        players::position(own, p);
        const proto::Anim a = anim::read(c, g_base, own, true);   // its form, motion and action go with its next Position
        if (a.form != g_own_logged.form) NXLOG_I(kTag, "replica: own player form %u -> %u", g_own_logged.form, a.form);
        g_own_logged = a;
        std::lock_guard<std::mutex> lk(g_mu);
        std::memcpy(g_own, p, sizeof g_own);
        g_own_head = guest::rd<float>(own + L::kHeading);
        g_own_air = players::airborne(own);
        g_own_anim = a;
        g_own_ok = true;
    }
    if (!logic_off) return;   // the game's own logic still places this stage (the settle): nothing is driven yet
    {
        std::lock_guard<std::mutex> lk(g_mu);
        if (g_held) return;
    }
    ++g_frames;
    if (t - g_bind_s >= 1.0) {
        g_bind_s = t;
        bind_residents();
    }
    std::vector<Pose> poses;
    std::map<uint16_t, std::vector<uint8_t>> looks;
    bool time_new = false;
    proto::WorldTime tm;
    size_t stale = 0;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        poses.reserve(g_ents.size());
        for (const auto& [id, e] : g_ents) {
            Pose p;
            if (!pose_at(e, t - kDelaySeconds, &p)) continue;
            if (!e.s.empty() && t - e.s.back().t > kStaleSeconds) {
                ++stale;
                if (e.kind == proto::EntityKind::Player) {   // a full refresh comes every 1 s: a player with none for 3 s is gone here
                    if (++g_stale_players <= 20 || g_stale_players % 200 == 0)
                        NXLOG_I(kTag, "replica: player %u has had no state for %.1f s (spawned %d): its body is not driven (removed)", e.key,
                                t - e.s.back().t, e.spawned ? 1 : 0);
                    continue;
                }
            }
            poses.push_back(p);
            if (e.kind == proto::EntityKind::Player && !e.look.empty()) looks[e.key] = e.look;
        }
        time_new = g_time_new;
        tm = g_time;
        g_time_new = false;
    }
    if (time_new) apply_time(c, tm);
    apply_despawns(c);
    size_t bound = 0;
    for (const Pose& p : poses) {
        if (p.kind != proto::EntityKind::Resident) continue;
        auto it = g_by_chara.find(p.key);
        uint64_t a = it != g_by_chara.end() ? it->second : 0;
        if (!guest::ok(a, L::kResidentChara + 4) || guest::rd<uint32_t>(a + L::kResidentChara) != p.key) {
            a = spawn_missing(c, p.key, t);
            if (!a) {
                ++g_missing;
                if (!g_missing_logged[p.key]) {
                    g_missing_logged[p.key] = true;
                    NXLOG_I(kTag, "replica: the server's resident %u has no actor on this client (not driven until a spawn works; logged once per key)",
                            p.key);
                }
                continue;
            }
        }
        set_resident(c, a, p.pos, p.heading);
        float rstep[3] = {};
        if (auto pit = g_res_last_pos.find(p.key); pit != g_res_last_pos.end()) {
            const float dx = p.pos[0] - pit->second[0], dy = p.pos[1] - pit->second[1], dz = p.pos[2] - pit->second[2];
            if (dx * dx + dy * dy + dz * dz <= kMaxStep * kMaxStep) {
                rstep[0] = dx;
                rstep[1] = dy;
                rstep[2] = dz;
            }
        }
        g_res_last_pos[p.key] = {p.pos[0], p.pos[1], p.pos[2]};
        players::set_step(c, g_base, a, rstep);
        remote_anim::resident(c, p.key, a, p.anim, t);
        ++bound;
        ++g_driven;
    }
    if (!g_first_drive && bound) {
        g_first_drive = true;
        NXLOG_I(kTag, "replica: driving %zu residents from the server's states now (%zu local kind-2 actors with an index)", bound, g_by_chara.size());
    }
    remove_local_only(c, poses, t);
    drive_players(c, poses, looks, member, t);
    if (t - g_log_s >= kLogSeconds) {
        g_log_s = t;
        size_t local_only = 0;
        for (const auto& [chara, a] : g_by_chara) {
            bool streamed = false;
            for (const Pose& p : poses) streamed |= p.kind == proto::EntityKind::Resident && p.key == chara;
            local_only += !streamed;
        }
        std::lock_guard<std::mutex> lk(g_mu);
        NXLOG_I(kTag, "replica: %zu entities (%zu stale > %.0f s); residents driven this frame %zu, local residents the server does not stream %zu, "
                      "resident drives %llu in all, misses %llu; players made %llu, removed %llu; rx states %llu rows %llu spawns %llu despawns %llu times %llu (unspawned rows %llu); "
                      "time writes %llu, weather writes %llu; residents spawned here %llu (refused %llu), removed on a despawn %llu, local-only removed %llu; "
                      "%llu frames",
                poses.size(), stale, kStaleSeconds, bound, local_only, static_cast<unsigned long long>(g_driven),
                static_cast<unsigned long long>(g_missing),
                static_cast<unsigned long long>(g_player_spawns), static_cast<unsigned long long>(g_player_removes),
                static_cast<unsigned long long>(g_rx_states), static_cast<unsigned long long>(g_rx_rows), static_cast<unsigned long long>(g_rx_spawns),
                static_cast<unsigned long long>(g_rx_despawns), static_cast<unsigned long long>(g_rx_times),
                static_cast<unsigned long long>(g_rx_unspawned_rows), static_cast<unsigned long long>(g_time_writes),
                static_cast<unsigned long long>(g_weather_writes), static_cast<unsigned long long>(g_res_spawned),
                static_cast<unsigned long long>(g_res_spawn_refused), static_cast<unsigned long long>(g_res_removed),
                static_cast<unsigned long long>(g_res_local_removed), static_cast<unsigned long long>(g_frames));
        for (unsigned s = 1; s < players::kSlots; ++s) {
            if (!g_made[s]) continue;
            float at[4] = {};
            const uint64_t ch = players::in_slot(g_base, s);
            players::position(ch, at);
            const uint64_t body = ch ? guest::rd<uint64_t>(ch + L::kPlayerBody) : 0;
            float st[3] = {};
            if (guest::ok(body, L::kBodyFlags + 2)) std::memcpy(st, reinterpret_cast<const void*>(body + L::kBodyStep), sizeof st);
            NXLOG_I(kTag, "replica: other player member %d in PM slot %u at %.1f %.1f %.1f (server said %.1f %.1f %.1f), body step %.2f %.2f %.2f; %s",
                    g_made_key[s], s, at[0], at[1], at[2], g_last_pos[s][0], g_last_pos[s][1], g_last_pos[s][2], st[0], st[1], st[2],
                    remote_anim::line(c, s, ch).c_str());
        }
        NXLOG_I(kTag, "replica: other players driven %llu frames, %llu of them moving; late player rows dropped %llu, stale player drops %llu; %s",
                static_cast<unsigned long long>(g_player_frames), static_cast<unsigned long long>(g_player_moving_frames),
                static_cast<unsigned long long>(g_rx_late_rows), static_cast<unsigned long long>(g_stale_players), remote_anim::totals().c_str());
    }
}

void alive_summary(std::vector<EntitySummary>* out) {
    out->clear();
    std::lock_guard<std::mutex> lk(g_mu);
    for (const auto& [k, e] : g_ents) {
        if (!e.spawned) continue;
        out->push_back({e.kind, e.key, e.actor_id});
    }
}

void replace_entities(const std::vector<proto::EntitySpawn>& spawns) {
    std::lock_guard<std::mutex> lk(g_mu);
    std::map<uint32_t, bool> keep;
    for (const proto::EntitySpawn& s : spawns) keep[id_of(s.kind, s.key)] = true;
    for (auto it = g_ents.begin(); it != g_ents.end();) {
        if (!keep.count(it->first)) {
            if (it->second.kind == proto::EntityKind::Resident) g_despawn_q.push_back(it->second.key);
            it = g_ents.erase(it);
        } else {
            ++it;
        }
    }
    for (const proto::EntitySpawn& s : spawns) {
        const uint32_t k = id_of(s.kind, s.key);
        Ent& e = g_ents[k];
        e.kind = s.kind;
        e.key = s.key;
        e.actor_id = s.actor_id;
        e.look = s.look;
        e.spawned = true;
        if (s.kind == proto::EntityKind::Resident && s.look.size() == residents::kRecordBytes) g_records[s.key] = s.look;
    }
}

}  // namespace nxrt::games::pkp::world::client::replica
