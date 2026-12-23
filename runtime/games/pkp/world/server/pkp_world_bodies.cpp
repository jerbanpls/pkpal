// SPDX-License-Identifier: GPL-3.0-or-later
// World server: the players' bodies in the server's game (pkp_world_bodies.h).
#include "world/server/pkp_world_bodies.h"

#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>

#include "core/pkp_guest.h"
#include "core/pkp_layout.h"
#include "nxrt/log.h"
#include "world/proto/pkp_world_proto.h"
#include "world/shared/pkp_world_players.h"

namespace nxrt::games::pkp::world::server::bodies {
namespace {

using proto::kTag;
namespace L = layout;
constexpr double kSettleSeconds = 2.0;   // after the stage comes up, before players are made (the stage's own players first)
constexpr float kSpacing = 70.0f;        // units beside slot 0 (~1 cm each; 70 = side by side, G0.1-RUNTIME)
constexpr float kSlot0DriftUnits = 5.0f; // H12: server-logic move on seated slot 0 above this is logged and snapped back
constexpr float kSlot0TurnRad = 0.02f;   // H12: heading-only turn threshold for slot 0

struct Seat {
    // under g_mu
    bool want = false;
    uint32_t gen = 0;            // +1 per seat(): the game thread applies a new seating once
    Seating seating;
    bool have_target = false, target_new = false;
    float target[3] = {}, heading = 0;
    // game thread
    uint32_t applied_gen = 0;    // the seating whose look / place / UUID were applied (slot 0) or whose body was made (1..3)
    unsigned uuid_stage = 0;     // the stage load and seating the UUID was written in
    uint32_t uuid_gen = 0;
    uint64_t applied = 0, warps = 0;
    bool made = false;           // we made the player in this slot (and have not seen it go)
    unsigned spawns = 0;
    // Standing-idle tracker for remote PM slots 1..3 (updates player+0x5150/+0x5154 for follower specialty AI 0x484c0)
    bool idle_tracked = false;
    float idle_last_pos[3] = {};
    double still_since_s = 0;
    uint8_t idle_flag = 0;
};
std::array<Seat, players::kSlots> g_seats;
std::mutex g_mu;
std::atomic<bool> g_slot0_seated{false};
uint64_t g_base = 0;
bool g_up = false;                   // game thread: the stage was up last frame
double g_up_s = 0;
unsigned g_loads = 0;
// H12 (game thread): last position/heading written to seated slot 0, to detect server-logic writes to slot 0.
bool g_slot0_tracked = false;
float g_slot0_last_pos[3] = {}, g_slot0_last_head = 0;
uint64_t g_slot0_drift_logs = 0;
std::string g_slot0_owner;           // game thread: last known owner of slot 0 (for before/after stage load logs)

double now_s() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

bool uuid_bytes(const std::string& hex, uint8_t out[16]) {
    if (!proto::valid_uuid(hex)) return false;
    for (int i = 0; i < 16; ++i) {
        unsigned v = 0;
        std::sscanf(hex.c_str() + 2 * i, "%2x", &v);
        out[i] = static_cast<uint8_t>(v);
    }
    return true;
}

std::string uuid_hex(const uint8_t* b) {
    char s[33];
    for (int i = 0; i < 16; ++i) std::snprintf(s + 2 * i, 3, "%02x", b[i]);
    return s;
}

// The slot's UUID into the stage save's member UUID table (R9 S11), once per stage load and seating.
void write_uuid(unsigned slot, const std::string& uuid) {
    const uint64_t r = guest::deref(g_base + L::kSaveRoot);
    uint8_t u[16];
    if (!guest::ok(r, L::kSlotUuids + players::kSlots * L::kSlotUuidStride) || !uuid_bytes(uuid, u)) {
        NXLOG_W(kTag, "bodies: slot %u's UUID %s not written into the member UUID table (save root 0x%llx)", slot, uuid.c_str(),
                static_cast<unsigned long long>(r));
        return;
    }
    uint8_t* at = reinterpret_cast<uint8_t*>(r + L::kSlotUuids + slot * L::kSlotUuidStride);
    const std::string was = uuid_hex(at);
    std::memcpy(at, u, 16);
    NXLOG_I(kTag, "bodies: member UUID table (save root + 0x%llx) slot %u: %s -> %s (flag byte before it 0x%02x)",
            static_cast<unsigned long long>(L::kSlotUuids), slot, was.c_str(), uuid.c_str(), at[-1]);
}

}  // namespace

void start(uint64_t base) {
    g_base = base;
    g_up = false;
    g_loads = 0;
    g_slot0_seated.store(false, std::memory_order_release);
    g_slot0_tracked = false;
    g_slot0_drift_logs = 0;
    g_slot0_owner.clear();
    std::lock_guard<std::mutex> lk(g_mu);
    for (Seat& s : g_seats) s = Seat{};
}

void stop() {
    g_base = 0;
    g_slot0_seated.store(false, std::memory_order_release);
}

bool slot0_seated() { return g_slot0_seated.load(std::memory_order_acquire); }

bool ready(unsigned pm_slot) {
    if (!g_base || pm_slot >= players::kSlots) return false;
    const Seat& s = g_seats[pm_slot];
    bool want = false;
    uint32_t gen = 0;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        want = s.want;
        gen = s.gen;
    }
    if (!want || !players::in_slot(g_base, pm_slot)) return false;
    if (pm_slot == 0) return s.applied_gen == gen && s.uuid_stage == g_loads && g_loads > 0;
    return s.made;
}

void seat(unsigned pm_slot, const Seating& st) {
    if (pm_slot >= players::kSlots) return;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        Seat& s = g_seats[pm_slot];
        s.want = true;
        s.seating = st;
        ++s.gen;
        s.have_target = false;   // no position until the player sends one
    }
    if (pm_slot == 0) g_slot0_seated.store(true, std::memory_order_release);
    NXLOG_I(kTag, "bodies: PM slot %u seated for %s (%s), look %s, %s", pm_slot, st.who.c_str(),
            pm_slot == 0 ? "the server's own body" : "a body made once the stage is up", st.look.size() == L::kLookBytes ? "given" : "random",
            st.has_pos ? ("starts at " + std::to_string(st.pos[0]) + " " + std::to_string(st.pos[1]) + " " + std::to_string(st.pos[2])).c_str()
                       : "starts beside slot 0 (no record position)");
}

void unseat(unsigned pm_slot, const std::string& who) {
    if (pm_slot >= players::kSlots) return;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        g_seats[pm_slot].want = false;
        g_seats[pm_slot].have_target = false;
    }
    if (pm_slot == 0) {
        g_slot0_seated.store(false, std::memory_order_release);
        NXLOG_I(kTag, "bodies: PM slot 0 (the server's own body) is idle again, left by %s", who.c_str());
    } else NXLOG_I(kTag, "bodies: PM slot %u to be removed (%s left)", pm_slot, who.c_str());
}

void on_travel() {
    std::lock_guard<std::mutex> lk(g_mu);
    unsigned n = 0;
    for (Seat& s : g_seats) {
        n += s.have_target;
        s.have_target = s.target_new = false;
        s.seating.has_pos = false;   // a remake after the move goes beside slot 0, never to the old area's spot
    }
    NXLOG_I(kTag, "bodies: area travel: %u bodies' targets and every seating's place forgotten (they name the old area)", n);
}

void drive(unsigned pm_slot, const float pos[3], float heading) {
    if (pm_slot >= players::kSlots) return;
    std::lock_guard<std::mutex> lk(g_mu);
    Seat& s = g_seats[pm_slot];
    std::memcpy(s.target, pos, sizeof s.target);
    s.heading = heading;
    s.have_target = s.target_new = true;
}

namespace {
// Game thread: each seated body to its player's newest position.
void apply_targets(::Ctx* c) {
    for (unsigned i = 0; i < players::kSlots; ++i) {
        Seat& s = g_seats[i];
        float t[3], h;
        bool fresh;
        {
            std::lock_guard<std::mutex> lk(g_mu);
            if (!s.have_target || !s.want) continue;
            std::memcpy(t, s.target, sizeof t);
            h = s.heading;
            fresh = s.target_new;
            s.target_new = false;
        }
        const uint64_t ch = players::in_slot(g_base, i);
        if (!ch) continue;
        if (i == 0) {   // the server's own body has a movement controller: warp on a new position, and watch for server-logic drift
            float p[4] = {};
            players::position(ch, p);
            bool drifted = false;
            if (g_slot0_tracked) {
                const float ex = p[0] - g_slot0_last_pos[0], ey = p[1] - g_slot0_last_pos[1], ez = p[2] - g_slot0_last_pos[2];
                const float d2 = ex * ex + ey * ey + ez * ez;
                if (d2 > kSlot0DriftUnits * kSlot0DriftUnits) {
                    drifted = true;
                    if (++g_slot0_drift_logs <= 10 || g_slot0_drift_logs % 600 == 0)
                        NXLOG_W(kTag, "bodies: server logic moved seated PM slot 0 (%s) from (%.1f %.1f %.1f) to (%.1f %.1f %.1f) (delta %.1f u; count %llu) — snapping back to player target",
                                g_slot0_owner.c_str(), g_slot0_last_pos[0], g_slot0_last_pos[1], g_slot0_last_pos[2], p[0], p[1], p[2],
                                std::sqrt(d2), static_cast<unsigned long long>(g_slot0_drift_logs));
                }
            }
            const float dx = p[0] - t[0], dy = p[1] - t[1], dz = p[2] - t[2];
            const bool moved = (fresh || drifted) && dx * dx + dy * dy + dz * dz >= kWarpUnits * kWarpUnits;
            const bool turned = fresh && (!g_slot0_tracked || std::fabs(h - g_slot0_last_head) > kSlot0TurnRad);
            if (!moved && !turned) continue;
            if (moved) {
                players::warp_to(c, g_base, ch, t);
                ++s.warps;
            }
            players::set_heading(c, ch, h);
            players::position(ch, p);
            std::memcpy(g_slot0_last_pos, p, sizeof g_slot0_last_pos);
            g_slot0_last_head = h;
            g_slot0_tracked = true;
        } else {
            players::set_transform(c, g_base, ch, t, h);
            uint64_t idle_base = ch;
            if (guest::ok(ch, 8)) {
                const uint64_t vt = guest::rd<uint64_t>(ch);
                if (vt && guest::ok(vt + 0x408ull, 8)) {
                    const uint64_t fn = guest::rd<uint64_t>(vt + 0x408ull);
                    if (fn) {
                        const uint64_t sub = guest::call(c, fn, ch);
                        if (sub && guest::ok(sub + L::kPlayerIdleFlag, 1)) idle_base = sub;
                    }
                }
            }
            if (guest::ok(idle_base + L::kPlayerIdleFlag, 1)) {
                const double now = now_s();
                const float dx = t[0] - s.idle_last_pos[0], dy = t[1] - s.idle_last_pos[1], dz = t[2] - s.idle_last_pos[2];
                const bool moved = !s.idle_tracked || (dx * dx + dy * dy + dz * dz > 4.0f);
                if (moved) {
                    std::memcpy(s.idle_last_pos, t, sizeof s.idle_last_pos);
                    s.idle_tracked = true;
                    s.still_since_s = now;
                    guest::wr<float>(idle_base + L::kPlayerIdleTimer, 0.0f);
                    guest::wr<uint8_t>(idle_base + L::kPlayerIdleFlag, 0);
                    s.idle_flag = 0;
                } else {
                    const float idle_s = static_cast<float>(now - s.still_since_s);
                    guest::wr<float>(idle_base + L::kPlayerIdleTimer, idle_s);
                    const uint8_t want_idle = idle_s >= 0.5f ? 1u : 0u;
                    guest::wr<uint8_t>(idle_base + L::kPlayerIdleFlag, want_idle);
                    if (want_idle != s.idle_flag) {
                        s.idle_flag = want_idle;
                        const uint64_t gm = guest::deref(g_base + L::kGameState);
                        constexpr uint64_t kGm8d = 0xad;
                        const uint8_t gm8d = (gm && guest::ok(gm + kGm8d, 1)) ? guest::rd<uint8_t>(gm + kGm8d) : 0;
                        const uint8_t gm90 = (gm && guest::ok(gm + L::kStateSession, 1)) ? guest::rd<uint8_t>(gm + L::kStateSession) : 0;
                        const uint64_t unlock28 = guest::call(c, g_base + M(0x122910), 0x28, 0xff);
                        NXLOG_I(kTag, "bodies: PM slot %u standing-idle -> %u (ch=0x%llx idle_base=0x%llx gm8d=0x%02x gm90=0x%02x u28=%u h=%.2f)",
                                i, static_cast<unsigned>(want_idle), static_cast<unsigned long long>(ch),
                                static_cast<unsigned long long>(idle_base), static_cast<unsigned>(gm8d),
                                static_cast<unsigned>(gm90), static_cast<unsigned>(unlock28 & 1u), h);
                    }
                }
            }
        }
        if (++s.applied == 1) NXLOG_I(kTag, "bodies: PM slot %u follows its player's own position now (%.1f %.1f %.1f)", i, t[0], t[1], t[2]);
    }
}

// Slot 0 (a 4th player in the server's own body): the player's look and place, once per seating and per stage load.
void seat_slot0(::Ctx* c, Seat& seat, const Seating& st, uint32_t gen) {
    const uint64_t ch = players::in_slot(g_base, 0);
    if (!ch) return;
    seat.applied_gen = gen;
    g_slot0_owner = st.who;
    const bool looked = st.look.size() == L::kLookBytes && players::set_look(c, g_base, ch, st.look);
    if (st.has_pos) {
        players::warp_to(c, g_base, ch, st.pos);
        players::set_heading(c, ch, st.heading);
    }
    float p[4] = {};
    players::position(ch, p);
    std::memcpy(g_slot0_last_pos, p, sizeof g_slot0_last_pos);
    g_slot0_last_head = st.has_pos ? st.heading : 0.f;
    g_slot0_tracked = true;
    NXLOG_I(kTag, "bodies: PM slot 0 is %s's body now (load %u, gen %u, body 0x%llx): look %s, %s (at %.1f %.1f %.1f)", st.who.c_str(),
            g_loads, gen, static_cast<unsigned long long>(ch), looked ? "set" : "kept (the world owner's)",
            st.has_pos ? "warped to its record's place" : "where it stood", p[0], p[1], p[2]);
}
}  // namespace

void game_frame(::Ctx* c, bool up) {
    if (!g_base) return;
    if (up) apply_targets(c);
    const double t = now_s();
    if (up != g_up) {
        g_up = up;
        if (up) {
            g_up_s = t;
            ++g_loads;
            g_seats[0].applied_gen = 0;   // the stage start made slot 0 again (0xb2920): a 4th player's look goes on it again
            g_slot0_tracked = false;
            std::string s0_who = "(idle)";
            {
                std::lock_guard<std::mutex> lk(g_mu);
                if (g_seats[0].want) s0_who = g_seats[0].seating.who;
            }
            NXLOG_I(kTag, "bodies: stage up (%u); PM slots 0..3 0x%llx 0x%llx 0x%llx 0x%llx; slot 0 owner after load: %s", g_loads,
                    static_cast<unsigned long long>(players::in_slot(g_base, 0)), static_cast<unsigned long long>(players::in_slot(g_base, 1)),
                    static_cast<unsigned long long>(players::in_slot(g_base, 2)), static_cast<unsigned long long>(players::in_slot(g_base, 3)),
                    s0_who.c_str());
        } else {
            std::string s0_who = "(idle)";
            {
                std::lock_guard<std::mutex> lk(g_mu);
                if (g_seats[0].want) s0_who = g_seats[0].seating.who;
            }
            g_slot0_tracked = false;
            NXLOG_I(kTag, "bodies: stage down (load %u, an area load): slot 0 owner before load: %s (body 0x%llx); slots 1..3 are made again when it is back",
                    g_loads, s0_who.c_str(), static_cast<unsigned long long>(players::in_slot(g_base, 0)));
        }
    }
    if (!up || t - g_up_s < kSettleSeconds) return;
    for (unsigned s = 0; s < players::kSlots; ++s) {
        Seat& seat = g_seats[s];
        bool want;
        uint32_t gen;
        Seating st;
        {
            std::lock_guard<std::mutex> lk(g_mu);
            want = seat.want;
            gen = seat.gen;
            if (want && (seat.applied_gen != gen || seat.uuid_stage != g_loads || seat.uuid_gen != gen || (s && !players::in_slot(g_base, s))))
                st = seat.seating;
        }
        if (want && (seat.uuid_stage != g_loads || seat.uuid_gen != gen)) {
            seat.uuid_stage = g_loads;
            seat.uuid_gen = gen;
            write_uuid(s, st.uuid);
        }
        if (s == 0) {
            if (want && seat.applied_gen != gen) seat_slot0(c, seat, st, gen);
            else if (!want) {
                g_slot0_tracked = false;
                g_slot0_owner.clear();
            }
            continue;
        }
        const uint64_t ch = players::in_slot(g_base, s);
        if (want && !ch) {
            float at[4] = {};
            if (st.has_pos && seat.spawns == 0) {
                std::memcpy(at, st.pos, sizeof st.pos);
            } else {   // no record, or a respawn after an area load (the record's place belongs to the old stage)
                if (!players::position(players::in_slot(g_base, 0), at)) continue;
                at[0] += kSpacing * static_cast<float>(s);
            }
            at[3] = 1.f;
            if (seat.made) NXLOG_I(kTag, "bodies: PM slot %u (%s) is gone (an area load wiped it): making it again", s, st.who.c_str());
            if (const uint64_t made = players::spawn_remote(c, g_base, s, s, at, st.look)) {
                seat.made = true;
                seat.applied_gen = gen;
                ++seat.spawns;
                players::set_heading(c, made, st.heading);
                NXLOG_I(kTag, "bodies: PM slot %u is %s's body (made %u times) at %.1f %.1f %.1f", s, st.who.c_str(), seat.spawns, at[0], at[1], at[2]);
            } else {
                std::lock_guard<std::mutex> lk(g_mu);
                seat.want = false;   // logged by spawn_remote; not tried every frame
                NXLOG_W(kTag, "bodies: PM slot %u for %s could not be made; the player is seated without a body", s, st.who.c_str());
            }
        } else if (want && ch && seat.applied_gen != gen) {
            seat.applied_gen = gen;   // a rejoin into a held slot: the body stays where it was
            NXLOG_I(kTag, "bodies: PM slot %u keeps its body for %s (a rejoin within the hold)", s, st.who.c_str());
        } else if (!want && seat.made) {
            if (ch) players::remove(c, g_base, s);
            seat.made = false;
            seat.spawns = 0;
            seat.uuid_stage = 0;
        }
    }
}

}  // namespace nxrt::games::pkp::world::server::bodies
