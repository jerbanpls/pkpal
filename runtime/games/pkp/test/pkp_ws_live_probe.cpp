// SPDX-License-Identifier: GPL-3.0-or-later
// Game layer, test tool (pkp_ws_live_probe.h): world-server Gate 0 G0.4 parts 2-3 and G0.5 (modding-docs/world-server/gate0).
// Off unless env NXRT_WS_LIVE is set. Times count from play mode's in_game first coming up (U). Shots: $NXRT_TEST_OUT/shots/ws_<name>.png.
//   U+8   shot live_start
//   U+10  the "logic off" switches named in NXRT_WS_LIVE_OFF (comma list; all = clock,weather,ai,pop,cm):
//         clock   fast-forward state R+0x4a4404 = 3 (0x1f79b8 then adds no dt, skips the 10 s resync, the rollover and the zone update)
//         weather stage m_flags R+0x13d3630 bit 1 (weather locked: 0x1fbbf4 rolls no new weather)
//         ai      the resident's own update 0x298b20 (vt 0x322f7f8 +0x108, called from the actor update 0x26b0f0 on the job
//                 workers) returns at once for every resident: needs, requests, AI component +0x2d30 (0x3cc8d0) and the rest
//         brain   only the component update 0x3cc8d0(actor+0x2d30) returns at once, for every resident
//         actor   the whole actor update 0x26b0f0 returns at once for every resident (all its components, 0x298b20 with them)
//         pop     the population driver 0xba8c0 returns at once (spawners, traces, respawn)
//         cm      the character manager frame 0x2ca740 returns at once (comfort tally, Environment Level)
//         env1 / env2 / env3  the environment sub-ticks 0x1e5c48 / 0x1ef1c0 / 0x1f7ce0 return at once (roles unknown)
//   U+12  the nearest creature its AI moved since U+10 is picked (PM+0x50 table), its update 0x298b20 returns at once from now
//         (NXRT_WS_LIVE_NPC_OFF=brain: only 0x3cc8d0), it is put 250 left of and 150 behind the player (NXRT_WS_LIVE_NPC=0: none)
//   U+12..U+34 its position and heading written every frame (vt+0x130 0x29e100 SetPosition, vt+0x150 0x29e230 SetHeading):
//         at A to U+18, at A + 500 x to U+26, at A again to U+34; shots npc_hold_a / _b (U+14 / U+17), npc_drive_1..4 (U+19 /
//         U+25 / U+27 / U+33)
//   U+35  shot clock_before; U+36 m_daytime += 12 h and the zone update 0x1f97d0(Env+0x58); shots U+38 / U+42
//   U+44  0x1f8604(Env+0x10, weather, lock 1, 0, -1) with the next weather id; shots U+47 / U+52
//   U+68  the next unset ability bit of 0x3f..0x42 (the bag size bits, m_functionFlag R+0x4a26a8) is set (the script opens the bag
//         before and after); U+90 shot end
// Every second: clock, day, zone, weather, kind-2 count, three creatures' positions, hook counts. Tag "wslive".
#include "test/pkp_ws_live_probe.h"
#include "core/pkp_guest.h"
#include "core/pkp_layout.h"

#include <atomic>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>

#include "nxrt/log.h"
#include "nxrt/qpc.h"
#include "nxrt/screenshot.h"

namespace nxrt::games::pkp {
namespace {

constexpr const char* kTag = "wslive";
// guest addresses (main-relative)
constexpr uint64_t kEnv = M(0x36e3c38);              // Env: +0x10 weather W, +0x58 clock C, +0x150c0 tick gate
constexpr uint64_t kResidentVt = M(0x3399840);        // resident actor vtable (ctor 0x294f20)
constexpr uint64_t kActorUpdate = M(0x291898), kResidentUpdate = M(0x2bdc38), kBrainUpdate = M(0x40fbf0), kBrainComp = 0x2d30, kPopDriver = M(0xc4940), kCmFrame = M(0x2f5660);
constexpr uint64_t kEnvTick1 = M(0x1fc528), kEnvTick2 = M(0x205aa0), kEnvTick3 = M(0x20e5e0);
constexpr uint64_t kZoneUpdate = M(0x2101a8), kSetWeather = M(0x20ef60);
// save root R offsets
constexpr uint64_t kDaytime = 0x1400b04, kElapsedDays = 0x1400b00,
                   kFastForward = 0x4b0d08, kStageFlags = 0x1400af8,
                   kWeatherId = 0x1400f1e, kFunctionFlag = 0x4aebac,
                   kCharStatus = 0x855ce0;
// actor offsets
constexpr uint64_t kActorId = 0x2a10, kActorChara = 0x3a9c;

enum Off : unsigned { kClock = 1, kWeather = 2, kAi = 4, kPop = 8, kCm = 16, kEnv1 = 32, kEnv2 = 64, kEnv3 = 128, kBrain = 256, kActor = 512 };

uint64_t g_base = 0;
bool g_on = false;
unsigned g_offs = 0;     // asked
bool g_npc = true;
bool g_npc_brain_only = false;
std::atomic<bool> g_in_game{false};
// read by hooks on any thread
std::atomic<unsigned> g_active{0};   // offs in force
std::atomic<uint64_t> g_target{0};   // the driven creature (its update skipped)
std::atomic<uint64_t> g_res_vt{0};
std::atomic<uint64_t> g_n_act{0}, g_n_act_no{0}, g_n_upd{0}, g_n_upd_no{0}, g_n_brain{0}, g_n_brain_no{0}, g_n_pop{0}, g_n_cm{0}, g_n_env1{0}, g_n_env2{0}, g_n_env3{0};

struct State {
    bool up = false;
    double up_since = 0, next_log = 0;
    int step = 0;
    uint64_t npc = 0;
    float ax = 0, ay = 0, az = 0, dx = 0, dz = 0, len = 0;
    float day0 = 0;
    uint64_t frames = 0;
    uint64_t last_counts[11] = {};
};
State g;

double now() { return static_cast<double>(qpc::ticks()) / static_cast<double>(qpc::freq()); }
uint64_t root() { const uint64_t r = guest::deref(g_base + layout::kSaveRoot); return guest::ok(r, kCharStatus + 0x30 * 0x41a) ? r : 0; }
uint64_t env() { const uint64_t e = guest::deref(g_base + kEnv); return guest::ok(e, 0x150c8) ? e : 0; }
uint64_t pm() { const uint64_t m = guest::deref(g_base + layout::kPlayerManager); return guest::ok(m, 0x300) ? m : 0; }
uint64_t me() { const uint64_t m = pm(); const uint64_t ch = m ? guest::deref(m + layout::kManagerPlayer) : 0; return guest::ok(ch, 0xb9a0ull) ? ch : 0; }
bool is_resident(uint64_t a) { return guest::ok(a, 0x3d20) && guest::rd<uint64_t>(a) == g_base + kResidentVt; }
uint64_t status(uint64_t a) {   // CharacterStatus record of a resident (+0x10 position, +0x20 heading)
    const uint64_t r = root();
    const uint32_t chara = guest::rd<uint32_t>(a + kActorChara);
    return r && chara < 0x41a ? r + kCharStatus + static_cast<uint64_t>(chara) * 0x30 : 0;
}

void shot(const char* name) {
    const char* out = std::getenv("NXRT_TEST_OUT");
    if (!out) return;
    std::error_code ec;
    const std::filesystem::path dir = std::filesystem::path(out) / "shots";
    std::filesystem::create_directories(dir, ec);
    const std::string p = (dir / (std::string("ws_") + name + ".png")).string();
    const bool ok = screenshot::request(p.c_str(), true);
    NXLOG_I(kTag, "shot %s -> %s (%s)", name, p.c_str(), ok ? "requested" : "FAILED");
}

// ---- hooks (any thread) ----

// 0x298b20(actor, s0 dt) and 0x3cc8d0(actor+0x2d30, s0 dt) return nothing the callers read.
bool skip_actor(uint64_t a, unsigned bit, bool target_here) {
    if (a < 0x1000000000ull) return false;
    if (target_here && a == g_target.load(std::memory_order_relaxed)) return true;
    return (g_active.load(std::memory_order_relaxed) & bit) && guest::rd<uint64_t>(a) == g_res_vt.load(std::memory_order_relaxed);
}
int on_actor_update(::Ctx* c, uint64_t, void*) {
    g_n_act.fetch_add(1, std::memory_order_relaxed);
    if (!skip_actor(c->x[0], kActor, false)) return 0;
    g_n_act_no.fetch_add(1, std::memory_order_relaxed);
    return 1;
}
int on_resident_update(::Ctx* c, uint64_t, void*) {
    g_n_upd.fetch_add(1, std::memory_order_relaxed);
    if (!skip_actor(c->x[0], kAi, !g_npc_brain_only)) return 0;
    g_n_upd_no.fetch_add(1, std::memory_order_relaxed);
    return 1;
}
int on_brain_update(::Ctx* c, uint64_t, void*) {
    g_n_brain.fetch_add(1, std::memory_order_relaxed);
    if (!skip_actor(c->x[0] - kBrainComp, kBrain, g_npc_brain_only)) return 0;
    g_n_brain_no.fetch_add(1, std::memory_order_relaxed);
    return 1;
}
template <unsigned Bit, std::atomic<uint64_t>* Count>
int on_skip(::Ctx*, uint64_t, void*) {
    Count->fetch_add(1, std::memory_order_relaxed);
    return (g_active.load(std::memory_order_relaxed) & Bit) ? 1 : 0;
}

// ---- steps (game thread) ----

const char* offs_text(unsigned m, char* buf, size_t n) {
    static const char* names[] = {"clock", "weather", "ai", "pop", "cm", "env1", "env2", "env3", "brain", "actor"};
    size_t k = 0;
    buf[0] = 0;
    for (int i = 0; i < 10; ++i)
        if (m & (1u << i)) k += std::snprintf(buf + k, n - k, "%s%s", k ? "," : "", names[i]);
    return k ? buf : "none";
}

void apply_offs(uint64_t r) {
    char b[96];
    if (g_offs & kClock) {
        NXLOG_I(kTag, "off clock: fast-forward state %u -> 3 (m_eTimeZone %u, daytime %.2f)", guest::rd<uint8_t>(r + kFastForward),
                guest::rd<uint8_t>(r + kFastForward - 1), guest::rd<float>(r + kDaytime));
        guest::wr<uint8_t>(r + kFastForward, 3);
    }
    if (g_offs & kWeather) {
        const uint8_t f = guest::rd<uint8_t>(r + kStageFlags);
        NXLOG_I(kTag, "off weather: stage m_flags 0x%02x -> 0x%02x (bit 1 = locked), weather %u", f, f | 2, guest::rd<uint8_t>(r + kWeatherId));
        guest::wr<uint8_t>(r + kStageFlags, f | 2);
    }
    g_active.store(g_offs, std::memory_order_relaxed);
    NXLOG_I(kTag, "logic off now: %s", offs_text(g_offs, b, sizeof b));
}

void log_residents(const char* why) {
    const uint64_t m = pm();
    if (!m) return;
    for (int i = 0; i < 64; ++i) {
        const uint64_t a = guest::deref(m + 0x50 + i * 8);
        if (!a) continue;
        const uint64_t s = is_resident(a) ? status(a) : 0;
        NXLOG_I(kTag, "%s: slot %d actor 0x%llx vt +0x%llx id 0x%04x chara %u pos %.1f %.1f %.1f head %.2f", why, i, static_cast<unsigned long long>(a),
                static_cast<unsigned long long>(guest::rd<uint64_t>(a) - g_base), guest::rd<uint16_t>(a + kActorId), guest::rd<uint32_t>(a + kActorChara),
                s ? guest::rd<float>(s + 0x10) : 0.f, s ? guest::rd<float>(s + 0x14) : 0.f, s ? guest::rd<float>(s + 0x18) : 0.f, s ? guest::rd<float>(s + 0x20) : 0.f);
    }
}

// Positions of the 64 kind-2 slots at U+10, to pick a creature its AI is moving.
float g_seen[64][2];
bool g_seen_ok[64];

void remember_residents() {
    const uint64_t m = pm();
    for (int i = 0; i < 64; ++i) {
        const uint64_t a = m ? guest::deref(m + 0x50 + i * 8) : 0;
        const uint64_t s = is_resident(a) ? status(a) : 0;
        g_seen_ok[i] = s != 0;
        if (s) { g_seen[i][0] = guest::rd<float>(s + 0x10); g_seen[i][1] = guest::rd<float>(s + 0x18); }
    }
}

void set_npc(::Ctx* c, float x, float y, float z, float head) {
    const uint64_t sp = guest::scratch(c, 0x200), pos = sp + 0x40;
    guest::wr<float>(pos, x);
    guest::wr<float>(pos + 4, y);
    guest::wr<float>(pos + 8, z);
    guest::wr<float>(pos + 12, 1.f);
    const uint64_t vt = guest::rd<uint64_t>(g.npc);
    guest::call(c, guest::rd<uint64_t>(vt + 0x130), g.npc, pos, 1, 0, 0, sp);              // 0x29e100 SetPosition(actor, &pos, body)
    guest::call_nf<1, 1>(c, guest::rd<uint64_t>(vt + 0x150), {g.npc}, {head}, nullptr, sp);  // 0x29e230 SetHeading(actor, s0)
}

// The nearest creature that moved since U+10 (else the nearest); its update skipped from now; put 250 left of and 150 behind the
// player (-z = away from the camera), facing the camera, and left there (the hold shows whether anything moves it).
void pick_npc(::Ctx* c) {
    const uint64_t m = pm(), ch = me();
    if (!m || !ch) return;
    const float px = guest::rd<float>(ch + layout::kPosition), py = guest::rd<float>(ch + layout::kPosition + 4), pz = guest::rd<float>(ch + layout::kPosition + 8);
    float best = 1e30f, best_moving = 1e30f;
    uint64_t nearest = 0, moving = 0;
    for (int i = 0; i < 64; ++i) {
        const uint64_t a = guest::deref(m + 0x50 + i * 8);
        const uint64_t s = is_resident(a) ? status(a) : 0;
        if (!s) continue;
        const float sx = guest::rd<float>(s + 0x10), sz = guest::rd<float>(s + 0x18), x = sx - px, z = sz - pz, d = x * x + z * z;
        const bool moved = g_seen_ok[i] && std::fabs(sx - g_seen[i][0]) + std::fabs(sz - g_seen[i][1]) > 20.f;
        if (d < best) { best = d; nearest = a; }
        if (moved && d < best_moving && d < 3000.f * 3000.f) { best_moving = d; moving = a; }
    }
    g.npc = moving ? moving : nearest;
    if (!g.npc) { NXLOG_W(kTag, "npc: no resident actor"); return; }
    const uint64_t s = status(g.npc);
    const float ox = guest::rd<float>(s + 0x10), oy = guest::rd<float>(s + 0x14), oz = guest::rd<float>(s + 0x18);
    g_target.store(g.npc, std::memory_order_relaxed);
    g.ax = px - 250.f; g.ay = py; g.az = pz - 150.f;
    g.dx = 1.f; g.dz = 0.f; g.len = 500.f;
    set_npc(c, g.ax, g.ay, g.az, 0.f);
    NXLOG_I(kTag, "npc: picked actor 0x%llx id 0x%04x chara %u (%s) at %.1f %.1f %.1f, player at %.1f %.1f %.1f; %s skipped for it now; "
                  "placed at %.1f %.1f %.1f facing 0 (the camera)",
            static_cast<unsigned long long>(g.npc), guest::rd<uint16_t>(g.npc + kActorId), guest::rd<uint32_t>(g.npc + kActorChara),
            moving ? "was moving" : "nearest, none moved", ox, oy, oz, px, py, pz, g_npc_brain_only ? "0x3cc8d0" : "0x298b20", g.ax, g.ay, g.az);
}

// Written every frame from U+12 to U+34: at A (the pick spot) until U+18, at B = A + 500 x from U+18, back at A from U+26
// (steps, so the shots show whether the picture follows the written position at once, later, or never); facing the way of the
// last step (+x = pi/2, -x = -pi/2; 0 before the first).
void drive_npc(::Ctx* c, double since) {
    if (!g.npc || !is_resident(g.npc)) return;
    const bool at_b = since >= 18 && since < 26;
    const float f = at_b ? 1.f : 0.f, head = since < 18 ? 0.f : at_b ? 1.5707963f : -1.5707963f;
    set_npc(c, g.ax + g.dx * g.len * f, g.ay, g.az + g.dz * g.len * f, head);
}

void npc_line(const char* why) {
    if (!g.npc) return;
    const uint64_t s = status(g.npc);
    NXLOG_I(kTag, "npc %s: status pos %.1f %.1f %.1f head %.2f; actor +0x20c0 %.1f %.1f %.1f; anchor %.1f %.1f %.1f", why,
            s ? guest::rd<float>(s + 0x10) : 0.f, s ? guest::rd<float>(s + 0x14) : 0.f, s ? guest::rd<float>(s + 0x18) : 0.f, s ? guest::rd<float>(s + 0x20) : 0.f,
            guest::rd<float>(g.npc + 0x20c0), guest::rd<float>(g.npc + 0x20c4), guest::rd<float>(g.npc + 0x20c8), g.ax, g.ay, g.az);
}

void write_clock(::Ctx* c, uint64_t r, uint64_t e) {
    const float before = guest::rd<float>(r + kDaytime), after = std::fmod(before + 43200.f, 86400.f);
    const uint8_t z0 = guest::rd<uint8_t>(e + 0x58 + 0x4c);
    guest::wr<float>(r + kDaytime, after);
    guest::call(c, g_base + kZoneUpdate, e + 0x58, 0, 0, 0, 0, guest::scratch(c));
    NXLOG_I(kTag, "clock write: m_daytime %.1f (%02d:%02d) -> %.1f (%02d:%02d), zone C+0x4c %u -> %u (0x1f97d0 called)", before,
            static_cast<int>(before) / 3600, static_cast<int>(before) / 60 % 60, after, static_cast<int>(after) / 3600, static_cast<int>(after) / 60 % 60, z0,
            guest::rd<uint8_t>(e + 0x58 + 0x4c));
}

void write_weather(::Ctx* c, uint64_t r, uint64_t e) {
    const uint8_t w0 = guest::rd<uint8_t>(r + kWeatherId), next = static_cast<uint8_t>(w0 == 3 ? 1 : 3);
    guest::call_nf<3, 2>(c, g_base + kSetWeather, {e + 0x10, next, 1}, {0.f, -1.f}, nullptr, guest::scratch(c));
    NXLOG_I(kTag, "weather write: 0x1f8604(W, %u, lock 1, 0, -1): m_weatherEffect %u -> %u, m_flags 0x%02x", next, w0, guest::rd<uint8_t>(r + kWeatherId),
            guest::rd<uint8_t>(r + kStageFlags));
}

void write_flag(uint64_t r) {
    const uint64_t f = r + kFunctionFlag;
    const uint8_t b7 = guest::rd<uint8_t>(f + 7), b8 = guest::rd<uint8_t>(f + 8);
    int bit = -1;
    for (int id = 0x3f; id <= 0x42; ++id)
        if (!(guest::rd<uint8_t>(f + (id >> 3)) & (1u << (id & 7)))) { bit = id; break; }
    if (bit < 0) { NXLOG_W(kTag, "flag: bag bits 0x3f..0x42 all set already (bytes %02x %02x)", b7, b8); return; }
    guest::wr<uint8_t>(f + (bit >> 3), guest::rd<uint8_t>(f + (bit >> 3)) | static_cast<uint8_t>(1u << (bit & 7)));
    NXLOG_I(kTag, "flag write: m_functionFlag bit 0x%x set (bytes +7 +8: %02x %02x -> %02x %02x)", bit, b7, b8, guest::rd<uint8_t>(f + 7), guest::rd<uint8_t>(f + 8));
}

void tick_log(double t, bool in_game) {
    const uint64_t r = root(), e = env(), m = pm();
    int n = 0;
    float p[3][3] = {};
    int k = 0;
    if (m)
        for (int i = 0; i < 64; ++i) {
            const uint64_t a = guest::deref(m + 0x50 + i * 8);
            if (!a) continue;
            ++n;
            if (k < 3 && a != g.npc && is_resident(a)) {
                const uint64_t s = status(a);
                if (s) { p[k][0] = guest::rd<float>(s + 0x10); p[k][1] = guest::rd<float>(s + 0x14); p[k][2] = guest::rd<float>(s + 0x18); ++k; }
            }
        }
    const uint64_t cnt[11] = {g_n_upd.load(), g_n_upd_no.load(), g_n_pop.load(), g_n_cm.load(), g_n_env1.load(), g_n_env2.load(), g_n_env3.load(),
                              g_n_brain.load(), g_n_brain_no.load(), g_n_act.load(), g_n_act_no.load()};
    uint64_t d[11];
    for (int i = 0; i < 11; ++i) { d[i] = cnt[i] - g.last_counts[i]; g.last_counts[i] = cnt[i]; }
    NXLOG_I(kTag, "tick U%+.0f in_game %d: daytime %.2f days %u ff %u zone %u weather %u flags 0x%02x env gate %u | kind-2 %d; others (%.0f %.0f %.0f) (%.0f %.0f %.0f) (%.0f %.0f %.0f) "
                  "| per s: actor %llu (skipped %llu) update %llu (skipped %llu) brain %llu (skipped %llu) pop %llu cm %llu env1 %llu env2 %llu env3 %llu | frames %llu",
            g.up ? t - g.up_since : -1.0, in_game ? 1 : 0, r ? guest::rd<float>(r + kDaytime) : 0.f, r ? guest::rd<uint32_t>(r + kElapsedDays) : 0u,
            r ? guest::rd<uint8_t>(r + kFastForward) : 0u, e ? guest::rd<uint8_t>(e + 0x58 + 0x4c) : 0u, r ? guest::rd<uint8_t>(r + kWeatherId) : 0u,
            r ? guest::rd<uint8_t>(r + kStageFlags) : 0u, e ? guest::rd<uint8_t>(e + 0x150c0) : 0u, n, p[0][0], p[0][1], p[0][2], p[1][0], p[1][1], p[1][2], p[2][0],
            p[2][1], p[2][2], static_cast<unsigned long long>(d[9]), static_cast<unsigned long long>(d[10]), static_cast<unsigned long long>(d[0]), static_cast<unsigned long long>(d[1]), static_cast<unsigned long long>(d[7]),
            static_cast<unsigned long long>(d[8]), static_cast<unsigned long long>(d[2]),
            static_cast<unsigned long long>(d[3]), static_cast<unsigned long long>(d[4]), static_cast<unsigned long long>(d[5]), static_cast<unsigned long long>(d[6]),
            static_cast<unsigned long long>(g.frames));
    if (g.npc && g.step >= 3 && g.step < 9) npc_line("tick");
}

void live_step(::Ctx* c, double t) {
    const uint64_t r = root(), e = env();
    if (!r || !e) return;
    const double since = t - g.up_since;
    // timeline: each step fires once when its time has come
    switch (g.step) {
    case 0: if (since >= 8) { shot("live_start"); g.step = 1; } break;
    case 1: if (since >= 10) { apply_offs(r); log_residents("before"); remember_residents(); g.step = 2; } break;
    case 2:
        if (since >= 12) {
            if (g_npc) { pick_npc(c); npc_line("picked"); }
            g.step = 3;
        }
        break;
    case 3: drive_npc(c, since); if (since >= 14) { npc_line("hold a"); shot("npc_hold_a"); g.step = 4; } break;
    case 4: drive_npc(c, since); if (since >= 17) { npc_line("hold b"); shot("npc_hold_b"); g.step = 5; } break;
    case 5:
    case 6:
    case 7:
    case 8: {
        if (since < 34) drive_npc(c, since);
        static const double shots[4] = {19, 25, 27, 33};   // 1 s and 7 s after the step to B, 1 s and 7 s after the step back to A
        if (since >= shots[g.step - 5]) {
            char name[32];
            std::snprintf(name, sizeof name, "npc_drive_%d", g.step - 4);
            npc_line(name);
            shot(name);
            ++g.step;
        }
        break;
    }
    case 9: if (since >= 35) { npc_line("after drive"); g.day0 = guest::rd<float>(r + kDaytime); shot("clock_before"); g.step = 10; } break;
    case 10:
        if (since >= 36) {
            NXLOG_I(kTag, "clock: m_daytime %.2f at U+35, %.2f now", g.day0, guest::rd<float>(r + kDaytime));
            write_clock(c, r, e);
            g.step = 11;
        }
        break;
    case 11: if (since >= 38) { shot("clock_after_2s"); g.step = 12; } break;
    case 12: if (since >= 42) { shot("clock_after_6s"); g.step = 13; } break;
    case 13: if (since >= 44) { write_weather(c, r, e); g.step = 14; } break;
    case 14: if (since >= 47) { shot("weather_3s"); g.step = 15; } break;
    case 15: if (since >= 52) { shot("weather_8s"); g.step = 16; } break;
    case 16: if (since >= 68) { write_flag(r); g.step = 17; } break;
    case 17: if (since >= 90) { npc_line("end"); log_residents("end"); shot("end"); g.step = 99; } break;
    default: break;
    }
}

void frame(bool in_game, double, play::GameFrame*) { g_in_game.store(in_game, std::memory_order_relaxed); }

void game_frame(::Ctx* c) {
    if (!g_on) return;
    ++g.frames;
    const double t = now();
    const bool in_game = g_in_game.load(std::memory_order_relaxed);
    if (in_game && !g.up) {
        g.up = true;
        if (g.up_since == 0) g.up_since = t;   // U is the first in_game only: a menu (the bag) or an event drops it for a while
        NXLOG_I(kTag, "in_game up (U%+.1f)", t - g.up_since);
    } else if (!in_game && g.up) {
        g.up = false;
        NXLOG_I(kTag, "in_game dropped");
    }
    if (g.up) live_step(c, t);
    if (t >= g.next_log) {
        g.next_log = t + 1.0;
        tick_log(t, in_game);
    }
}

unsigned parse_offs(const char* v) {
    if (!v) return 0;
    std::string s = v;
    unsigned m = 0;
    size_t i = 0;
    while (i <= s.size()) {
        const size_t j = s.find(',', i);
        const std::string w = s.substr(i, j == std::string::npos ? std::string::npos : j - i);
        if (w == "all") m |= kClock | kWeather | kAi | kPop | kCm;
        else if (w == "clock") m |= kClock;
        else if (w == "weather") m |= kWeather;
        else if (w == "ai") m |= kAi;
        else if (w == "pop") m |= kPop;
        else if (w == "cm") m |= kCm;
        else if (w == "env1") m |= kEnv1;
        else if (w == "env2") m |= kEnv2;
        else if (w == "env3") m |= kEnv3;
        else if (w == "brain") m |= kBrain;
        else if (w == "actor") m |= kActor;
        if (j == std::string::npos) break;
        i = j + 1;
    }
    return m;
}

void install(const FeatureInstall& in) {
    const char* v = std::getenv("NXRT_WS_LIVE");
    g_on = v && *v && *v != '0';
    g_base = in.base;
    g = State{};
    if (!g_on) return;
    g_offs = parse_offs(std::getenv("NXRT_WS_LIVE_OFF"));
    const char* npc = std::getenv("NXRT_WS_LIVE_NPC");
    g_npc = !(npc && *npc == '0');
    const char* npc_off = std::getenv("NXRT_WS_LIVE_NPC_OFF");
    g_npc_brain_only = npc_off && std::strcmp(npc_off, "brain") == 0;
    g_active.store(0);
    g_target.store(0);
    g_res_vt.store(in.base + kResidentVt);
    in.hooks.add_entry(in.base + kActorUpdate, &on_actor_update);
    in.hooks.add_entry(in.base + kResidentUpdate, &on_resident_update);
    in.hooks.add_entry(in.base + kBrainUpdate, &on_brain_update);
    in.hooks.add_entry(in.base + kPopDriver, &on_skip<kPop, &g_n_pop>);
    in.hooks.add_entry(in.base + kCmFrame, &on_skip<kCm, &g_n_cm>);
    in.hooks.add_entry(in.base + kEnvTick1, &on_skip<kEnv1, &g_n_env1>);
    in.hooks.add_entry(in.base + kEnvTick2, &on_skip<kEnv2, &g_n_env2>);
    in.hooks.add_entry(in.base + kEnvTick3, &on_skip<kEnv3, &g_n_env3>);
    char b[96];
    NXLOG_I(kTag, "world-server live probe on: offs asked %s, npc %d", offs_text(g_offs, b, sizeof b), g_npc ? 1 : 0);
}

void remove() {
    g_on = false;
    g_active.store(0);
    g_target.store(0);
}

}  // namespace

const Feature kWsLiveProbeFeature = {.name = "ws_live_probe", .install = &install, .remove = &remove, .frame = &frame, .game_frame = &game_frame};

}  // namespace nxrt::games::pkp
