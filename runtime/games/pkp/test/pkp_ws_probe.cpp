// SPDX-License-Identifier: GPL-3.0-or-later
// Game layer, test tool (pkp_ws_probe.h): the world-server Gate 0 spikes (modding-docs/world-server/gate0/G0.1 and G0.6). Off unless
// env NXRT_WS_PROBE is set:
//   g01   5 s after play mode's in_game first comes up: 0x289b40(PM, s, s, 1, 0) for PM slots 1..3 (net index = slot), init mode
//         ch+0x2474 written 0 (else never drawn), look built, each warped (0x275760) beside slot 0; then slot 2 walks a circle
//         (SetPosition 0x2765b0 every game frame) for kCircleSeconds. NXRT_WS_PROBE_SPLIT=1|2: the per-slot variants of runs g01e/g01f.
//   g06   the same moment: slot 0 is deleted (0x28b760(PM, 0)) and made again as net index 2 (0x289b40(PM, 0, 2, 0, 0), id 0x1003), warped
//         back to where it stood; then net 0 / net 1 go into PM slots 1 / 2 and both walk a circle.
//   g02   G0.2 cost: the g01 spawn without the circle (all four players stand), plus a "rate:" line every second: game frames in
//         that wall second, the m_daytime advance per wall second, the residents' mean / max speed (CharacterStatus R+0x835af0 +
//         chara*0x30, +0x10 position) in units per wall second and per game frame, and slot 0's speed (it walks from the script).
// After in_game drops and comes back (an area load) with slots 1..3 empty, the spawn runs again (logged as a respawn).
// Every second: per PM slot the pointer, id (+0x27fe), +0x5a34 / +0x5a38 / +0x5a39, vf+0x200 (local), vf+0x478 (IsMine), whether
// 0x281360(PM, &own id) finds it, the position (+0x20c0 and vtable slot 2's), then the lookup of 0x1001..0x1004, PM's id count +0x2ac,
// the kind-2 actor count (PM+0x50..+0x250), the time of day and the game-frame count. Tag "wsprobe".
#include "test/pkp_ws_probe.h"
#include "core/pkp_guest.h"
#include "core/pkp_layout.h"

#include <atomic>
#include <cmath>
#include <cstdlib>
#include <cstring>

#include "nxrt/frame_limiter.h"
#include "nxrt/log.h"
#include "nxrt/play.h"
#include "nxrt/qpc.h"

namespace nxrt::games::pkp {
namespace {

constexpr const char* kTag = "wsprobe";
constexpr uint64_t kSpawn = M(0x2b1460), kDelete = M(0x2b3680), kWarp = M(0x29bf80), kSetPos = M(0x29cee4), kLookup = M(0x2a8384);
constexpr uint64_t kPool = 0x10, kIdCount = 0x2ac, kKind2 = 0x50;
constexpr uint64_t kId = 0x2a10, kNet = 0x6868;
constexpr uint64_t kVfGetPos = 0x10, kVfLocal = 0x208, kVfMine = 0x4a0;
constexpr uint64_t kLook = 0x39c8, kLookLoad = M(0x304c6c), kLookApply = M(0x304fa0);
constexpr uint64_t kModeCur = 0x1ff1;  // mode state machine ch+0x1eb0: +0x1ec1 current, +0x1ec2 requested
constexpr unsigned kPlace = 1;
constexpr uint64_t kInitMode = 0x2624; // u16, 0x263160's 2nd argument (ch+0x1ec0+0x5b4)
constexpr uint64_t kDaytimeA = 0x1400b04, kDaytimeB = 0x1400c04;  // static doc's m_daytime / tt probe's time of day (float s)
constexpr double kSettle = 5.0, kCircleSeconds = 45.0, kRadius = 90.0, kOmega = 0.9;
constexpr float kSpacing = 70.0f;

constexpr uint64_t kResidentVt = M(0x3399840), kActorChara = 0x3a9c, kCharStatus = 0x855ce0;

enum class Mode { Off, G01, G06, G02 };
Mode g_mode = Mode::Off;
uint64_t g_base = 0;
std::atomic<bool> g_in_game{false};

struct State {
    bool up = false;            // in_game seen
    double up_since = 0.0;
    bool spawned = false, diffed = false;
    unsigned spawns = 0, loads = 0;
    double spawn_at = 0.0, next_log = 0.0;
    float center[4][4] = {};    // circle centres per PM slot
    bool circling[4] = {};
    uint64_t frames = 0;
    // g02 rate line: the previous second's sample
    double rate_t = 0.0;
    uint64_t rate_frames = 0;
    float rate_day = 0.f;
    float res_pos[64][3] = {};
    bool res_ok[64] = {};
    float me_pos[3] = {};
    bool me_ok = false;
};
State g;

double now() { return static_cast<double>(qpc::ticks()) / static_cast<double>(qpc::freq()); }
uint64_t pm() { const uint64_t p = guest::deref(g_base + layout::kPlayerManager); return guest::ok(p, 0x6000) ? p : 0; }
uint64_t slot(uint64_t m, unsigned s) { return guest::deref(m + layout::kManagerPlayer + 8 * s); }
bool live(uint64_t ch) { return guest::ok(ch, 0xb9a0ull) && guest::ok(guest::rd<uint64_t>(ch), 0x500); }
uint64_t vf(::Ctx* c, uint64_t ch, uint64_t off) { return guest::call(c, guest::rd<uint64_t>(guest::rd<uint64_t>(ch) + off), ch); }

uint64_t lookup(::Ctx* c, uint64_t m, uint16_t id) {
    const uint64_t sp = guest::scratch(c);
    guest::wr<uint64_t>(sp + 0x10, id);
    return guest::call(c, g_base + kLookup, m, sp + 0x10, 0, 0, 0, sp);
}

void warp(::Ctx* c, uint64_t ch, const float* pos) {
    const uint64_t sp = guest::scratch(c);
    guest::wr<uint64_t>(sp, 0);   // the stack argument (u8 0)
    std::memcpy(reinterpret_cast<void*>(sp + 0x10), pos, 16);
    guest::call_n<8>(c, g_base + kWarp, {ch, sp + 0x10, 0, 1, 1, 1, 0, 0}, sp);
}

void set_pos(::Ctx* c, uint64_t ch, const float* pos) {
    const uint64_t sp = guest::scratch(c);
    std::memcpy(reinterpret_cast<void*>(sp + 0x10), pos, 16);
    guest::call(c, g_base + kSetPos, ch, sp + 0x10, 1, 0, 0, sp);
}

void read_pos(uint64_t ch, float* out) { std::memcpy(out, reinterpret_cast<const void*>(ch + layout::kPosition), 16); }

// 0x28bcb4 loads the look (0x2d7fcc + 0x2d81f4 on the appearance component ch+0x37a8, at 0x28c30c..0x28c350) only when vf+0x200
// (local) is true; Link Play remotes get theirs from the record (0x289d34). Run 1 (g01out) showed slots 1..3 alive, simulated and
// placed but not drawn. So a non-local spawn builds its look here: 0x2d7fcc(A, 1) = generate (random parts, written to
// m_CharacterCreate[A+0x0c] of the rig's save copy), then 0x2d81f4(A) = schedule the model.
void build_look(::Ctx* c, uint64_t ch) {
    const uint64_t a = ch + kLook;
    guest::call(c, g_base + kLookLoad, a, 1);
    guest::call(c, g_base + kLookApply, a);
    NXLOG_I(kTag, "look: built for 0x%llx (A+0x08 id 0x%x, A+0x0c index %u, parts %02x %02x %02x %02x %02x %02x)",
            static_cast<unsigned long long>(ch), guest::rd<uint16_t>(a + 8), guest::rd<uint32_t>(a + 0xc), guest::rd<uint8_t>(a + 0x18),
            guest::rd<uint8_t>(a + 0x19), guest::rd<uint8_t>(a + 0x1a), guest::rd<uint8_t>(a + 0x1b), guest::rd<uint8_t>(a + 0x1c),
            guest::rd<uint8_t>(a + 0x1d));
}

// place = 1: 0x28bcb4 also sets the mode state machine to 2 (0x276d10(ch+0x1eb0, ch, 2, 0, 0, 0), 0x28bf84) and warps to the
// own position; not needed, place 0 gives mode 2/2 too (g01f). Runs 2 and 3 (g01b place 0 + look, g01c place 1 + look): not drawn. The one setup difference left: 0x289b40 passes init mode
// 0x91 to 0x263160 (stored u16 ch+0x2474) for pmSlot != 0 once GM+0x12 (stage ready) is set and the island phase is normal; slot 0
// gets 0. Run 4 splits it: env NXRT_WS_PROBE_SPLIT=1 makes slot 1 local=0 + ch+0x2474 written 0 after, slot 2 local=1 (init mode 0,
// local index 1), slot 3 the control: slots 1 and 2 drawn, slot 3 not (g01e). So the default now is: place 1, local 0, ch+0x2474
// written 0, look built. NXRT_WS_PROBE_SPLIT=2 (g01f) prices the other two steps: slot 2 without the look, slot 3 with place 0.
uint64_t spawn(::Ctx* c, uint64_t m, unsigned s, unsigned net) {
    const char* sv = std::getenv("NXRT_WS_PROBE_SPLIT");
    const int split = g_mode == Mode::G01 && sv ? std::atoi(sv) : 0;
    const unsigned local = split == 1 && s == 2 ? 1u : 0u;
    const unsigned place = split == 2 && s == 3 ? 0u : kPlace;
    const bool clear = split == 1 ? s == 1 : true, look = !(split == 2 && s == 2);
    const uint64_t r = guest::call(c, g_base + kSpawn, m, s, net, place, local);
    NXLOG_I(kTag, "spawn: 0x289b40(PM, slot %u, net %u, %u, %u) = 0x%llx id 0x%x", s, net, place, local, static_cast<unsigned long long>(r),
            live(r) ? guest::rd<uint16_t>(r + kId) : 0u);
    if (!live(r)) return r;
    NXLOG_I(kTag, "spawn: slot %u: init mode +0x2474 = 0x%x (%s), +0x5a39 %u, mode %u/%u", s, guest::rd<uint16_t>(r + kInitMode),
            clear ? "writing 0" : "kept", guest::rd<uint8_t>(r + 0x6869ull), guest::rd<uint8_t>(r + kModeCur), guest::rd<uint8_t>(r + kModeCur + 1));
    if (clear) guest::wr<uint16_t>(r + kInitMode, 0);
    if (look && (vf(c, r, kVfLocal) & 0xff) == 0) build_look(c, r);
    return r;
}

void place_beside(::Ctx* c, uint64_t m, unsigned s, uint64_t ch, bool circle) {
    const uint64_t me = slot(m, 0);
    if (!live(me) || !live(ch)) return;
    float p[4];
    read_pos(me, p);
    p[0] += kSpacing * static_cast<float>(s);
    warp(c, ch, p);
    read_pos(ch, g.center[s]);
    g.circling[s] = circle;
    NXLOG_I(kTag, "place: slot %u warped to %.1f %.1f %.1f, now at %.1f %.1f %.1f", s, p[0], p[1], p[2], g.center[s][0], g.center[s][1],
            g.center[s][2]);
}

void do_spawn(::Ctx* c, uint64_t m) {
    ++g.spawns;
    NXLOG_I(kTag, "spawn round %u (mode %s, loads seen %u)", g.spawns, g_mode == Mode::G06 ? "g06" : g_mode == Mode::G02 ? "g02" : "g01", g.loads);
    if (g_mode == Mode::G06) {
        const uint64_t old = slot(m, 0);
        float p[4] = {};
        if (live(old)) read_pos(old, p);
        NXLOG_I(kTag, "g06: slot 0 was 0x%llx id 0x%x net %u at %.1f %.1f %.1f; deleting", static_cast<unsigned long long>(old),
                live(old) ? guest::rd<uint16_t>(old + kId) : 0u, live(old) ? guest::rd<uint8_t>(old + kNet) : 0u, p[0], p[1], p[2]);
        guest::call(c, g_base + kDelete, m, 0);
        NXLOG_I(kTag, "g06: after delete slot 0 = 0x%llx, id count %d", static_cast<unsigned long long>(slot(m, 0)),
                guest::rd<int32_t>(m + kIdCount));
        const uint64_t me = spawn(c, m, 0, 2);
        if (live(me)) {
            warp(c, me, p);
            float q[4];
            read_pos(me, q);
            NXLOG_I(kTag, "g06: own player warped back to %.1f %.1f %.1f, now %.1f %.1f %.1f", p[0], p[1], p[2], q[0], q[1], q[2]);
        }
        for (unsigned s = 1; s <= 2; ++s) place_beside(c, m, s, spawn(c, m, s, s - 1), true);
    } else {
        for (unsigned s = 1; s <= 3; ++s) place_beside(c, m, s, spawn(c, m, s, s), g_mode == Mode::G01 && s == 2);
    }
    g.spawned = true;
    g.spawn_at = now();
}

void circle(::Ctx* c, uint64_t m, double t) {
    if (t - g.spawn_at > kCircleSeconds) return;
    const double a = (t - g.spawn_at) * kOmega;
    for (unsigned s = 1; s < 4; ++s) {
        const uint64_t ch = slot(m, s);
        if (!g.circling[s] || !live(ch)) continue;
        float p[4] = {g.center[s][0] + static_cast<float>(kRadius * std::cos(a)), g.center[s][1],
                      g.center[s][2] + static_cast<float>(kRadius * std::sin(a)), g.center[s][3]};
        set_pos(c, ch, p);
    }
}

// Once, 8 s after the spawn: the u32 words where slot 1 differs from slot 0, in the player (0xab10) and in the object at +0x18b0
// (what 0x2d81f4 reads through 0x69e3b0), skipping pointer pairs. Finds the flag that keeps a spawned player undrawn.
void diff_words(const char* what, uint64_t a, uint64_t b, uint64_t size) {
    char line[512];
    int n = 0, cnt = 0, shown = 0;
    for (uint64_t o = 0; o + 4 <= size; o += 4) {
        const uint32_t x = guest::rd<uint32_t>(a + o), y = guest::rd<uint32_t>(b + o);
        if (x == y) continue;
        if (o % 8 == 0 && o + 8 <= size) {
            const uint64_t px = guest::rd<uint64_t>(a + o), py = guest::rd<uint64_t>(b + o);
            if (px > 0x1000000000ull && py > 0x1000000000ull) { o += 4; continue; }
        }
        ++cnt;
        if (shown >= 600) continue;
        ++shown;
        n += std::snprintf(line + n, sizeof line - n, " +%llx:%x/%x", static_cast<unsigned long long>(o), x, y);
        if (n > 400) {
            NXLOG_I(kTag, "diff %s:%s", what, line);
            n = 0;
        }
    }
    if (n) NXLOG_I(kTag, "diff %s:%s", what, line);
    NXLOG_I(kTag, "diff %s: %d words differ (%d shown)", what, cnt, shown);
}

void diff_players(::Ctx* c, uint64_t m) {
    const uint64_t a = slot(m, 0), b = slot(m, 1);
    if (!live(a) || !live(b)) return;
    diff_words("player 0 vs 1", a, b, 0xb9a0ull);
    const uint64_t ma = guest::rd<uint64_t>(a + 0x19d0ull), mb = guest::rd<uint64_t>(b + 0x19d0ull);
    NXLOG_I(kTag, "diff: +0x18b0 = 0x%llx / 0x%llx", static_cast<unsigned long long>(ma), static_cast<unsigned long long>(mb));
    const uint64_t ra = guest::ok(ma, 0x100) ? guest::call(c, g_base + M(0x720370), ma) : 0, rb = guest::ok(mb, 0x100) ? guest::call(c, g_base + M(0x720370), mb) : 0;
    NXLOG_I(kTag, "diff: 0x69e3b0 = 0x%llx / 0x%llx, +0xd3e %x / %x", static_cast<unsigned long long>(ra), static_cast<unsigned long long>(rb),
            guest::ok(ra, 0xd40) ? guest::rd<uint8_t>(ra + 0xd3e) : 0xffu, guest::ok(rb, 0xd40) ? guest::rd<uint8_t>(rb + 0xd3e) : 0xffu);
    if (guest::ok(ma, 0x2000) && guest::ok(mb, 0x2000)) diff_words("+0x18b0 object 0 vs 1", ma, mb, 0x2000);
    if (guest::ok(ra, 0x2000) && guest::ok(rb, 0x2000) && ra != ma) diff_words("0x69e3b0 object 0 vs 1", ra, rb, 0x2000);
}

void log_state(::Ctx* c, uint64_t m, bool in_game) {
    for (unsigned s = 0; s < 4; ++s) {
        const uint64_t ch = slot(m, s);
        if (!live(ch)) {
            NXLOG_I(kTag, "slot %u: empty (0x%llx)", s, static_cast<unsigned long long>(ch));
            continue;
        }
        const uint16_t id = guest::rd<uint16_t>(ch + kId);
        float p[4], q[3] = {};
        read_pos(ch, p);
        const uint64_t gp = vf(c, ch, kVfGetPos);
        if (guest::ok(gp, 12)) std::memcpy(q, reinterpret_cast<const void*>(gp), 12);
        NXLOG_I(kTag, "slot %u: 0x%llx id 0x%x pmslot %u net %u local %u vf200 %llu vf478 %llu lookup %s pos %.1f %.1f %.1f get %.1f %.1f %.1f "
                "head %.2f mode %u/%u", s, static_cast<unsigned long long>(ch), id, guest::rd<uint32_t>(ch + layout::kPlayerMode), guest::rd<uint8_t>(ch + kNet),
                guest::rd<uint8_t>(ch + layout::kPlayerModeByte), static_cast<unsigned long long>(vf(c, ch, kVfLocal) & 0xff),
                static_cast<unsigned long long>(vf(c, ch, kVfMine) & 0xff), lookup(c, m, id) == ch ? "hit" : "miss", p[0], p[1], p[2], q[0], q[1],
                q[2], guest::rd<float>(ch + layout::kHeading), guest::rd<uint8_t>(ch + kModeCur), guest::rd<uint8_t>(ch + kModeCur + 1));
    }
    char ids[160];
    int n = 0;
    for (uint16_t id = 0x1001; id <= 0x1004; ++id) {
        const uint64_t r = lookup(c, m, id);
        int at = -1;
        for (unsigned s = 0; s < 4; ++s)
            if (r && slot(m, s) == r) at = static_cast<int>(s);
        n += std::snprintf(ids + n, sizeof ids - n, " 0x%x->%d", id, at);
    }
    unsigned kind2 = 0;
    for (unsigned i = 0; i < 64; ++i)
        if (guest::deref(m + kKind2 + 8 * i)) ++kind2;
    const uint64_t r = guest::deref(g_base + layout::kSaveRoot);
    const bool rok = guest::ok(r, kDaytimeB + 4);
    NXLOG_I(kTag, "world: in_game %d frames %llu lookups%s idcount %d kind2 %u daytimeA 0x%x (%.3f) daytimeB %.2f", in_game ? 1 : 0,
            static_cast<unsigned long long>(g.frames), ids, guest::rd<int32_t>(m + kIdCount), kind2, rok ? guest::rd<uint32_t>(r + kDaytimeA) : 0u,
            rok ? guest::rd<float>(r + kDaytimeA) : 0.f, rok ? guest::rd<float>(r + kDaytimeB) : 0.f);
}

// g02: what one wall second of the sim did. Residents walking about give the creature speed (their CharacterStatus position, as
// the G0.5 probe reads it): a sim that assumes 60 steps a second shows up as a speed per wall second that falls with the tick rate.
void log_rate(uint64_t m, double t) {
    const uint64_t r = guest::deref(g_base + layout::kSaveRoot);
    if (!guest::ok(r, kCharStatus + 0x30 * 0x41a)) return;
    const float day = guest::rd<float>(r + kDaytimeA);
    const double dt = t - g.rate_t;
    int moving = 0, residents = 0;
    double sum = 0.0, top = 0.0;
    for (unsigned i = 0; i < 64; ++i) {
        const uint64_t a = guest::deref(m + kKind2 + 8 * i);
        if (!guest::ok(a, 0x3d20) || guest::rd<uint64_t>(a) != g_base + kResidentVt) { g.res_ok[i] = false; continue; }
        const uint32_t chara = guest::rd<uint32_t>(a + kActorChara);
        if (chara >= 0x41a) { g.res_ok[i] = false; continue; }
        ++residents;
        const uint64_t s = r + kCharStatus + static_cast<uint64_t>(chara) * 0x30;
        const float p[3] = {guest::rd<float>(s + 0x10), guest::rd<float>(s + 0x14), guest::rd<float>(s + 0x18)};
        if (g.res_ok[i] && g.rate_t > 0.0) {
            const double d = std::hypot(p[0] - g.res_pos[i][0], p[2] - g.res_pos[i][2]);
            if (d > 1.0 && d < 2000.0) {
                ++moving;
                sum += d;
                top = d > top ? d : top;
            }
        }
        std::memcpy(g.res_pos[i], p, sizeof p);
        g.res_ok[i] = true;
    }
    double me_d = 0.0;
    const uint64_t me = slot(m, 0);
    if (live(me)) {
        float p[4];
        read_pos(me, p);
        if (g.me_ok) me_d = std::hypot(p[0] - g.me_pos[0], p[2] - g.me_pos[2]);
        std::memcpy(g.me_pos, p, 12);
        g.me_ok = true;
    }
    if (g.rate_t > 0.0 && dt > 0.2) {
        const double fr = static_cast<double>(g.frames - g.rate_frames);
        const double mean = moving ? sum / moving : 0.0;
        NXLOG_I(kTag, "rate: %.3f s wall, %.0f frames (%.1f/s); daytime +%.3f (%.3f per wall s); residents %d moving %d mean %.1f max %.1f "
                "units/s (%.2f / %.2f per frame); slot 0 %.1f units/s (%.2f per frame)", dt, fr, fr / dt, day - g.rate_day, (day - g.rate_day) / dt,
                residents, moving, mean / dt, top / dt, fr > 0 ? mean / fr : 0.0, fr > 0 ? top / fr : 0.0, me_d / dt, fr > 0 ? me_d / fr : 0.0);
    }
    g.rate_t = t;
    g.rate_frames = g.frames;
    g.rate_day = day;
}

bool g_null_gpu = false;   // env NXRT_BOOT_GFX = null
void frame(bool in_game, double, play::GameFrame*) { g_in_game.store(in_game, std::memory_order_relaxed); }

// With the null GPU ([boot] gfx = null) play mode's in_game never comes up (runs g02a: 0 for 215 s while the world ticked), so
// "in the world" is read from the game instead: PM slot 0 alive and at least one kind-2 actor (residents) loaded.
bool world_up(uint64_t m) {
    if (!g_null_gpu) return g_in_game.load(std::memory_order_relaxed);
    if (!live(slot(m, 0))) return false;
    for (unsigned i = 0; i < 64; ++i)
        if (guest::deref(m + kKind2 + 8 * i)) return true;
    return false;
}

// g02 with env NXRT_WS_CAP=n: boot at the configured rate, then pace the game to n fps (the limiter's target, what [display]
// fps_limit sets) once the own player's arrival action (id 100 on [ch+0x18b8]+0x984) has run and ended. A 20 fps boot was too slow
// for the script's fixed menu times (runs g02a / g02d stayed behind the title, slot 0 at the title spot -1949.8 8249.3).
int g_cap = 0;
int g_arrival = 0;   // 0 waiting for action 100, 1 running, 2 done (capped)
void cap_after_arrival(uint64_t m) {
    if (g_cap <= 0 || g_arrival == 2) return;
    const uint64_t me = slot(m, 0);
    if (!live(me)) return;
    const uint64_t a = guest::rd<uint64_t>(me + 0x19d8ull);
    const uint32_t act = guest::ok(a, 0x988) ? guest::rd<uint32_t>(a + 0x984) : 0;
    if (g_arrival == 0 && act == 100) {
        g_arrival = 1;
        NXLOG_I(kTag, "arrival action 100 running (frame %llu)", static_cast<unsigned long long>(g.frames));
    } else if (g_arrival == 1 && act != 100) {
        g_arrival = 2;
        FrameLimiter* lim = play::limiter();
        if (lim) lim->set_target_fps(static_cast<double>(g_cap));
        NXLOG_I(kTag, "arrived (frame %llu): limiter target -> %d fps (%s), effective %.2f", static_cast<unsigned long long>(g.frames), g_cap,
                lim ? "set" : "no limiter", lim ? lim->effective_fps() : 0.0);
    }
}

void game_frame(::Ctx* c) {
    if (g_mode == Mode::Off) return;
    ++g.frames;
    const uint64_t m = pm();
    if (!m || !guest::ok(guest::deref(m + kPool), 0x100)) return;
    const double t = now();
    const bool in_game = world_up(m);
    if (!in_game) {
        if (g.up) {
            g.up = false;
            ++g.loads;
            NXLOG_I(kTag, "in_game dropped (load %u); slots 1..3 now 0x%llx 0x%llx 0x%llx", g.loads, static_cast<unsigned long long>(slot(m, 1)),
                    static_cast<unsigned long long>(slot(m, 2)), static_cast<unsigned long long>(slot(m, 3)));
        }
    } else if (!g.up) {
        g.up = true;
        g.up_since = t;
        NXLOG_I(kTag, "in_game up; slots 0..3 0x%llx 0x%llx 0x%llx 0x%llx", static_cast<unsigned long long>(slot(m, 0)),
                static_cast<unsigned long long>(slot(m, 1)), static_cast<unsigned long long>(slot(m, 2)), static_cast<unsigned long long>(slot(m, 3)));
        if (g.spawned && !slot(m, 1) && !slot(m, 2) && !slot(m, 3)) {
            NXLOG_I(kTag, "area load wiped slots 1..3: spawning again");
            g.spawned = false;
        }
    }
    if (in_game && !g.spawned && t - g.up_since > kSettle) do_spawn(c, m);
    if (in_game && g.spawned) circle(c, m, t);
    if (in_game && g.spawned && !g.diffed && t - g.spawn_at > 8.0) {
        g.diffed = true;
        diff_players(c, m);
    }
    if (g_mode == Mode::G02) cap_after_arrival(m);
    if (t >= g.next_log) {
        g.next_log = t + 1.0;
        log_state(c, m, in_game);
        if (g_mode == Mode::G02) log_rate(m, t);
    }
}

void install(const FeatureInstall& in) {
    const char* v = std::getenv("NXRT_WS_PROBE");
    g_mode = !v ? Mode::Off : std::strcmp(v, "g01") == 0 ? Mode::G01 : std::strcmp(v, "g06") == 0 ? Mode::G06 : std::strcmp(v, "g02") == 0 ? Mode::G02 : Mode::Off;
    g_base = in.base;
    g = State{};
    const char* gfx = std::getenv("NXRT_BOOT_GFX");
    g_null_gpu = gfx && std::strcmp(gfx, "null") == 0;
    const char* cap = std::getenv("NXRT_WS_CAP");
    g_cap = cap ? std::atoi(cap) : 0;
    g_arrival = 0;
    if (g_mode != Mode::Off) NXLOG_I(kTag, "world-server probe on: %s", v);
}

void remove() { g_mode = Mode::Off; }

}  // namespace

const Feature kWsProbeFeature = {.name = "ws_probe", .install = &install, .remove = &remove, .frame = &frame, .game_frame = &game_frame};

}  // namespace nxrt::games::pkp
