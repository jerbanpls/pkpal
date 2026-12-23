// SPDX-License-Identifier: GPL-3.0-or-later
// Game layer, test tool (pkp_ws_move_probe.h): world-server Gate 0 G0.7 (modding-docs/world-server/gate0/G0.7-RUNTIME.md). The script
// walks the own player (PM slot 0) with the left stick; this probe stands in for the server: it starts an action on the player with
// the game's own StartAction (vt +0x338, 0x27d9a4(ch, id, 0, 0, 1, 0, 0, 0), the shape of the game's own calls) and pulls the player
// back, while the stick input keeps coming. Off unless env NXRT_WS_MOVE is set (NXRT_WS_MOVE_ACTION = the action id, default 881 =
// 0x371, the Rock Smash swing). Times: U = play mode's in_game first up, M = the first frame slot 0 moved after U+12 (the script's walk).
//   U+8     A0: StartAction while standing (baseline: does the call play the move at all)
//   M+1.5     A1: StartAction while walking
//   M+3       P1: pull-back once with SetPosition 0x2765b0(ch, &pos at M+2.5, 1)
//   M+4.5     P2: pull-back once with the warp 0x275760(ch, &pos at M+4, 0, 1, 1, 1, 0, 0, 0)
//   M+6..6.6  P3: warp to the pos at M+6 every frame (a server holding the player)
//   M+7.8     A2: StartAction while running (the script holds B from M+7)
//   jump 1    A3: StartAction on the first airborne frame (body +0xb8 bit 3) between M+8.8 and M+10.5
//   jump 2    P4: warp to the take-off point on the 6th airborne frame (M+11..12.5)
//   jump 3    A5: StartAction on the 12th airborne frame (after M+12.8)
//   M+15      A6: StartAction standing; M+15.4 P5: warp 100 units -z during it
// (run g07a had an older timeline: P1 at M+4, P2 at M+6, P3 = SetPosition every frame M+8..9, A2 at M+12, A3 + P4 in one jump.)
// Every frame from U+6 to M+30 one "mv:" line: pos (+0x20c0), heading (+0x2404), mode state +0x1ec1 / +0x1ec2, action id
// ([+0x18b8]+0x984), body flags (+0xb8), body velocity x/z (+0x40), movement step x/z (+0x30), the per-frame distance, the event.
// Shots: $NXRT_TEST_OUT/shots/mv_<name>.png. Tag "wsmove".
#include "test/pkp_ws_move_probe.h"
#include "core/pkp_guest.h"
#include "core/pkp_layout.h"

#include <array>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>

#include "nxrt/frame_limiter.h"
#include "nxrt/log.h"
#include "nxrt/play.h"
#include "nxrt/qpc.h"
#include "nxrt/screenshot.h"

namespace nxrt::games::pkp {
namespace {

constexpr const char* kTag = "wsmove";
constexpr uint64_t kSetPos = M(0x29cee4), kWarp = M(0x29bf80);
constexpr uint64_t kVtStartAction = layout::kActorStartAction;
constexpr uint64_t kBody = 0x19c8, kActionComp = 0x19d8, kActionId = 0x984,
                   kModeCur = 0x1ff1;
constexpr uint64_t kBodyStep = 0x30, kBodyVel = 0x40, kBodyFlags = 0xb8;

uint64_t g_base = 0;
bool g_on = false;
uint32_t g_action = 881;
int g_cap = 0;
std::atomic<bool> g_in_game{false};

struct State {
    bool up = false, logging = false;
    double up_since = 0.0, walk_at = 0.0;
    bool walking = false;
    bool done[16] = {};
    float last[4] = {}, mark3[4] = {}, mark5[4] = {}, mark8[4] = {}, takeoff[4] = {};
    bool have_last = false;
    bool was_air = false;
    int jumps = 0, air_frames = 0, arrival = 0;
    uint64_t frames = 0;
};
State g;

double now() { return static_cast<double>(qpc::ticks()) / static_cast<double>(qpc::freq()); }
uint64_t me() {
    const uint64_t m = guest::deref(g_base + layout::kPlayerManager);
    if (!guest::ok(m, 0x300)) return 0;
    const uint64_t ch = guest::deref(m + layout::kManagerPlayer);
    return guest::ok(ch, 0xb9a0ull) && guest::ok(guest::rd<uint64_t>(ch), 0x500) ? ch : 0;
}
void read_pos(uint64_t ch, float* out) { std::memcpy(out, reinterpret_cast<const void*>(ch + layout::kPosition), 16); }

void shot(const char* name) {
    const char* out = std::getenv("NXRT_TEST_OUT");
    if (!out) return;
    std::error_code ec;
    const std::filesystem::path dir = std::filesystem::path(out) / "shots";
    std::filesystem::create_directories(dir, ec);
    const std::string p = (dir / (std::string("mv_") + name + ".png")).string();
    const bool ok = screenshot::request(p.c_str(), true);
    NXLOG_I(kTag, "shot %s (%s)", name, ok ? "requested" : "FAILED");
}

uint32_t action_id(uint64_t ch) {
    const uint64_t a = guest::rd<uint64_t>(ch + kActionComp);
    return guest::ok(a, kActionId + 4) ? guest::rd<uint32_t>(a + kActionId) : 0xffffffffu;
}

void start_action(::Ctx* c, uint64_t ch, const char* why) {
    const uint64_t fn = guest::rd<uint64_t>(guest::rd<uint64_t>(ch) + kVtStartAction);
    const uint32_t before = action_id(ch);
    const uint64_t r = guest::call_n<8>(c, fn, {ch, g_action, 0, 0, 1, 0, 0, 0});
    NXLOG_I(kTag, "event %s: StartAction(0x%x) via vt+0x338 = 0x%llx: returned %llu, action id %u -> %u, mode %u/%u", why, g_action,
            static_cast<unsigned long long>(fn - g_base), static_cast<unsigned long long>(r & 0xff), before, action_id(ch),
            guest::rd<uint8_t>(ch + kModeCur), guest::rd<uint8_t>(ch + kModeCur + 1));
}

void set_pos(::Ctx* c, uint64_t ch, const float* pos) {
    const uint64_t sp = guest::scratch(c);
    std::memcpy(reinterpret_cast<void*>(sp + 0x10), pos, 16);
    guest::call(c, g_base + kSetPos, ch, sp + 0x10, 1, 0, 0, sp);
}

void warp(::Ctx* c, uint64_t ch, const float* pos) {
    const uint64_t sp = guest::scratch(c);
    guest::wr<uint64_t>(sp, 0);
    std::memcpy(reinterpret_cast<void*>(sp + 0x10), pos, 16);
    guest::call_n<8>(c, g_base + kWarp, {ch, sp + 0x10, 0, 1, 1, 1, 0, 0}, sp);
}

void log_frame(uint64_t ch, double t, const char* ev) {
    float p[4];
    read_pos(ch, p);
    const uint64_t b = guest::rd<uint64_t>(ch + kBody);
    const bool bok = guest::ok(b, 0xd0);
    const double d = g.have_last ? std::hypot(p[0] - g.last[0], p[2] - g.last[2]) : 0.0;
    NXLOG_I(kTag, "mv: f %llu U%+.3f M%+.3f pos %.1f %.1f %.1f head %.2f d %.2f mode %u/%u act %u flags 0x%x vel %.2f %.2f step %.2f %.2f%s%s",
            static_cast<unsigned long long>(g.frames), t - g.up_since, g.walking ? t - g.walk_at : -99.0, p[0], p[1], p[2],
            guest::rd<float>(ch + layout::kHeading), d, guest::rd<uint8_t>(ch + kModeCur), guest::rd<uint8_t>(ch + kModeCur + 1), action_id(ch),
            bok ? guest::rd<uint16_t>(b + kBodyFlags) : 0xffffu, bok ? guest::rd<float>(b + kBodyVel) : 0.f, bok ? guest::rd<float>(b + kBodyVel + 8) : 0.f,
            bok ? guest::rd<float>(b + kBodyStep) : 0.f, bok ? guest::rd<float>(b + kBodyStep + 8) : 0.f, ev[0] ? " | " : "", ev);
}

bool once(int i) {
    if (g.done[i]) return false;
    g.done[i] = true;
    return true;
}

void step(::Ctx* c, uint64_t ch, double t) {
    float p[4];
    read_pos(ch, p);
    const double u = t - g.up_since;
    const uint64_t b = guest::rd<uint64_t>(ch + kBody);
    const bool air = guest::ok(b, 0xd0) && (guest::rd<uint16_t>(b + kBodyFlags) & 8) != 0;
    std::string ev;
    // env NXRT_WS_CAP=n: pace to n fps once the arrival action (100) has ended (a 20 fps boot misses the script's menu times)
    const uint32_t act = action_id(ch);
    if (g_cap > 0 && g.arrival == 0 && act == 100) g.arrival = 1;
    if (g_cap > 0 && g.arrival == 1 && act != 100) {
        g.arrival = 2;
        if (FrameLimiter* lim = play::limiter()) lim->set_target_fps(static_cast<double>(g_cap));
        NXLOG_I(kTag, "arrived at U%+.3f: limiter target -> %d fps", u, g_cap);
        ev = "arrived, capped";
    }
    if (u > 6.0) g.logging = true;
    if (u > 8.0 && once(0)) {
        shot("a0_before");
        start_action(c, ch, "A0 standing");
        ev = "A0";
    }
    if (u > 8.4 && once(1)) shot("a0_during");
    const double moved = g.have_last ? std::hypot(p[0] - g.last[0], p[2] - g.last[2]) : 0.0;
    // a walk step, not the arrival teleport of the load (run g07c: d 99.8 with the arrival action 100 running)
    if (!g.walking && u > 12.0 && moved > 1.0 && moved < 50.0 && action_id(ch) == 0) {
        g.walking = true;
        g.walk_at = t;
        NXLOG_I(kTag, "walk detected at U%+.3f", u);
        ev = "walk start";
    }
    if (g.walking) {
        const double mt = t - g.walk_at;
        // run g07b timeline (script g07.nxs: +z walk M..M+3.5, -z walk to M+7, +z run with B, R at about M+9 / M+11.5 / M+13,
        // stop at M+14.5)
        if (mt > 1.5 && once(2)) {
            shot("a1_before");
            start_action(c, ch, "A1 walking");
            ev = "A1";
        }
        if (mt > 1.9 && once(3)) shot("a1_during");
        if (mt > 2.5 && once(4)) std::memcpy(g.mark3, p, 16);
        if (mt > 3.0 && once(5)) {
            set_pos(c, ch, g.mark3);
            ev = "P1 SetPosition once back to the M+2.5 point";
        }
        if (mt > 4.0 && once(7)) std::memcpy(g.mark5, p, 16);
        if (mt > 4.5 && once(8)) {
            shot("p2_before");
            warp(c, ch, g.mark5);
            ev = "P2 warp once back to the M+4 point";
        }
        if (mt > 4.6 && once(6)) shot("p2_after");
        if (mt > 6.0 && once(9)) std::memcpy(g.mark8, p, 16);
        if (mt > 6.0 && mt < 6.6) {
            warp(c, ch, g.mark8);
            if (ev.empty()) ev = "P3 warp hold";
        }
        if (mt > 7.8 && once(10)) {
            shot("a2_before");
            start_action(c, ch, "A2 running");
            ev = "A2";
        }
        if (mt > 8.2 && once(11)) shot("a2_during");
        if (air && !g.was_air) {
            ++g.jumps;
            g.air_frames = 0;
            std::memcpy(g.takeoff, g.last, 16);
            NXLOG_I(kTag, "take-off %d at M%+.3f", g.jumps, mt);
            if (ev.empty()) ev = "take-off";
        }
        if (air) ++g.air_frames;
        if (!air && g.was_air) {
            NXLOG_I(kTag, "landing after %d airborne frames", g.air_frames);
            if (ev.empty()) ev = "landing";
        }
        if (air && mt > 8.8 && mt < 10.5 && g.air_frames == 1 && once(12)) {
            start_action(c, ch, "A3 at take-off");
            shot("a3_air");
            ev = "A3";
        }
        if (air && mt > 11.0 && mt < 12.5 && g.air_frames == 6 && once(13)) {
            float q[4];
            std::memcpy(q, g.takeoff, 16);
            warp(c, ch, q);
            shot("p4_air");
            ev = "P4 warp mid-jump to the take-off point";
        }
        if (air && mt > 12.8 && g.air_frames == 12 && once(14)) {
            start_action(c, ch, "A5 near the apex");
            shot("a5_air");
            ev = "A5";
        }
        if (mt > 15.0 && once(15)) {
            start_action(c, ch, "A6 standing (for P5)");
            ev = "A6";
        }
        if (mt > 15.4 && once(16)) {
            float q[4];
            std::memcpy(q, p, 16);
            q[2] -= 100.f;
            shot("p5_before");
            warp(c, ch, q);
            ev = "P5 warp 100 back during the action";
        }
        if (mt > 15.5 && once(17)) shot("p5_after");
        if (mt > 30.0) g.logging = false;
    }
    g.was_air = air;
    if (g.logging) log_frame(ch, t, ev.c_str());
    std::memcpy(g.last, p, 16);
    g.have_last = true;
}

void frame(bool in_game, double, play::GameFrame*) { g_in_game.store(in_game, std::memory_order_relaxed); }

void game_frame(::Ctx* c) {
    if (!g_on) return;
    ++g.frames;
    // Play mode's in_game ("the game called ProcessInput within 4 frames or 100 ms") stayed false at a 20 fps limit until 127 s (run
    // g07c), so the world itself counts too: PM slot 0 alive and a kind-2 actor (resident) loaded.
    bool in_game = g_in_game.load(std::memory_order_relaxed);
    if (!in_game && me()) {
        const uint64_t m = guest::deref(g_base + layout::kPlayerManager);
        for (unsigned i = 0; i < 64 && !in_game; ++i) in_game = guest::deref(m + 0x50 + 8 * i) != 0;
    }
    const double t = now();
    if (!in_game) {
        if (g.up) NXLOG_I(kTag, "in_game dropped at frame %llu", static_cast<unsigned long long>(g.frames));
        g.up = false;
        return;
    }
    if (!g.up && g.up_since == 0.0) {
        g.up_since = t;
        NXLOG_I(kTag, "in_game up");
    }
    g.up = true;
    const uint64_t ch = me();
    if (ch) step(c, ch, t);
}

void install(const FeatureInstall& in) {
    const char* v = std::getenv("NXRT_WS_MOVE");
    g_on = v && *v && std::strcmp(v, "0") != 0;
    g_base = in.base;
    g = State{};
    if (const char* a = std::getenv("NXRT_WS_MOVE_ACTION")) g_action = static_cast<uint32_t>(std::strtoul(a, nullptr, 0));
    const char* cap = std::getenv("NXRT_WS_CAP");
    g_cap = cap ? std::atoi(cap) : 0;
    if (g_on) NXLOG_I(kTag, "world-server move probe on: action 0x%x", g_action);
}

void remove() { g_on = false; }

}  // namespace

const Feature kWsMoveProbeFeature = {.name = "ws_move_probe", .install = &install, .remove = &remove, .frame = &frame, .game_frame = &game_frame};

}  // namespace nxrt::games::pkp
