// SPDX-License-Identifier: GPL-3.0-or-later
// Game layer, test tool (pkp_ws_world_probe.h): world-server Gate 0 spikes G0.3 / G0.4 (modding-docs/world-server/gate0). Off unless
// env NXRT_WS_WORLD is set. Times count from play mode's in_game first coming up. Shots go to $NXRT_TEST_OUT/shots/ws_<name>.png.
//   save   +8 s shot; +10 s the autosave is asked now (world-dirty byte 1, 0x4577e4(AS, 1, 0)); every change of the autosave step
//          (GM+0x3bb5e0) is logged with its time and the frames / longest game frame spent in the step before (the snapshot copy
//          runs on the game thread). NXRT_WS_WORLD_BACKUP=1 passes backup = 1. NXRT_WS_WORLD_MOVE=<stage>: 5 s after the save is back at idle, the area move by stage
//          0xbd5a0(GM+0x3bb600, stage, 0, 1, 0, 0); the next in_game logs the stage loader's GM+0x18..0x24 and is shot.
//   block  G0.4: one cell record of our own through the replication leaf 0x20eda0(world, &{stream}, &cell, &flags 1, &out) over a
//          stream on a 0x1c-byte buffer (0x1789f78 init, 0x1789fe0 set buffer, 0x178a004 + 0x1789fb0 after, as 0x20ea80 does).
//          +8 s shot; +10 s a 2-high pillar of the ground's natural block right of the player (air -> block) and a 2-cell hole in the
//          ground in front of it, toward the camera (block -> air); shots +0.5 s / +3 s; +6 s the same records again (expect no change); +9 s
//          reverted (shot +3 s after). Cell bytes before / after, out, the found bit R+0x7416cc and the world-dirty byte are logged.
// Every second: stage, player position, autosave step / flags. Tag "wsworld".
#include "test/pkp_ws_world_probe.h"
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

constexpr const char* kTag = "wsworld";
constexpr uint64_t kMoveByStage = M(0xc7ae0);
constexpr uint64_t kCellApply = M(0x226ae0), kStreamInit = M(0x18d0218), kStreamSet = M(0x18d0280), kStreamEnd = M(0x18d02a4), kStreamFree = M(0x18d0250);
constexpr uint64_t kNaturalTable = M(0x35fa640);   // GOT: -> u8 per block id, 0 = natural terrain (0x20eda0's cVar4)
constexpr uint64_t kFoundBit = 0x75f7b4;       // R + : the dig-spot found bits 0x980ca0 sets
constexpr uint64_t kRecSize = 0x1c;

enum class Mode { Off, Save, Block };
Mode g_mode = Mode::Off;
uint64_t g_base = 0;
std::atomic<bool> g_in_game{false};

struct Cell { int x = 0, y = 0, z = 0; uint16_t orig = 0; uint8_t b2 = 0; bool used = false; };

struct State {
    bool up = false;
    double up_since = 0, next_log = 0, last_frame = 0;
    unsigned loads = 0;
    // save
    bool shot0 = false, asked = false, saved = false, moved = false, move_shot = false;
    double ask_at = 0, step_since = 0, idle_at = 0;
    uint32_t step = 0;
    uint64_t step_frames = 0;
    double step_max_dt = 0, base_max_dt = 0, base_sum = 0;
    uint64_t base_n = 0;
    // block
    int phase = 0;
    double phase_at = 0;
    Cell pillar[2], hole[2];
    uint16_t pillar_id = 0;   // the pillar column's ground block
    uint64_t frames = 0;
};
State g;

double now() { return static_cast<double>(qpc::ticks()) / static_cast<double>(qpc::freq()); }
uint64_t gm() { const uint64_t p = guest::deref(g_base + layout::kGameState); return guest::ok(p, layout::kTripRecord + 0x20) ? p : 0; }
uint64_t root() { const uint64_t r = guest::deref(g_base + layout::kSaveRoot); return guest::ok(r, kFoundBit + 8) ? r : 0; }
uint64_t world() { const uint64_t w = guest::deref(g_base + layout::kWorld); return guest::ok(w, 0x6000040) ? w : 0; }
uint64_t me() {
    const uint64_t m = guest::deref(g_base + layout::kPlayerManager);
    const uint64_t ch = guest::ok(m, 0x100) ? guest::deref(m + layout::kManagerPlayer) : 0;
    return guest::ok(ch, 0xb9a0ull) ? ch : 0;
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

// ---- cells ----

uint64_t cell_addr(uint64_t w, int x, int y, int z) {
    if (x < 0 || x > 2047 || z < 0 || z > 2047 || y < 0 || y > 127) return 0;
    const uint64_t map = guest::rd<uint64_t>(w + layout::kWorldChunkMap), cells = guest::rd<uint64_t>(w + layout::kWorldCells);
    if (!guest::ok(map, 0x2000) || !cells) return 0;
    const uint16_t chunk = guest::rd<uint16_t>(map + static_cast<uint64_t>((x >> 5) + (z >> 5) * 64) * 2);
    if (chunk >= layout::kChunkSlots) return 0;
    const uint64_t a = cells + chunk * layout::kChunkBytes + static_cast<uint64_t>((x & 31) | ((z & 31) << 5) | (y << 10)) * 3;
    return guest::ok(a, 3) ? a : 0;
}
uint16_t cell_u16(uint64_t w, int x, int y, int z) { const uint64_t a = cell_addr(w, x, y, z); return a ? guest::rd<uint16_t>(a) : 0xffff; }
uint8_t cell_b2(uint64_t w, int x, int y, int z) { const uint64_t a = cell_addr(w, x, y, z); return a ? guest::rd<uint8_t>(a + 2) : 0xff; }
uint8_t natural_of(uint16_t id) {
    const uint64_t t = guest::deref(g_base + kNaturalTable);
    return guest::ok(t + id, 1) ? guest::rd<uint8_t>(t + id) : 0xff;
}
uint32_t cell_word(int x, int y, int z) { return (static_cast<uint32_t>(x) & 0xfff) | ((static_cast<uint32_t>(y) & 0xff) << 12) | (static_cast<uint32_t>(z) << 20); }

// The top solid row of column (x, z) at or below y0 (searching 6 rows down); -1 if none.
int ground_row(uint64_t w, int x, int y0, int z) {
    for (int y = y0; y >= std::max(0, y0 - 6); --y)
        if ((cell_u16(w, x, y, z) & 0x7ff) != 0) return y;
    return -1;
}

// One record {+8 block id, +0xc upper bits, +0x18 0xff, rest 0} through 0x20eda0 with flags 1 (cell body only).
void apply(::Ctx* c, uint64_t w, int x, int y, int z, uint16_t id, uint8_t upper, const char* why) {
    const uint64_t sp = guest::scratch(c, 0x400);
    const uint64_t stream = sp + 0x10, holder = sp + 0x80, cellp = sp + 0x90, flags = sp + 0x94, out = sp + 0x98, rec = sp + 0xa0;
    std::memset(reinterpret_cast<void*>(stream), 0, 0x200);
    guest::wr<uint16_t>(rec + 8, id);
    guest::wr<uint8_t>(rec + 0xc, upper);
    guest::wr<uint16_t>(rec + 0x18, 0xff);
    guest::wr<uint32_t>(cellp, cell_word(x, y, z));
    guest::wr<uint8_t>(flags, 1);
    guest::wr<uint8_t>(out, 0);
    const uint64_t r = root();
    const uint8_t found0 = r ? guest::rd<uint8_t>(r + kFoundBit) : 0xff, dirty0 = guest::rd<uint8_t>(g_base + layout::kWorldDirty);
    const uint16_t before = cell_u16(w, x, y, z);
    const uint8_t b2 = cell_b2(w, x, y, z);
    const double t0 = now();
    guest::call(c, g_base + kStreamInit, stream, 0, 0, 0, 0, sp);
    guest::call(c, g_base + kStreamSet, stream, rec, 0, kRecSize, 0, sp);
    guest::wr<uint64_t>(holder, stream);
    guest::wr<uint64_t>(holder + 8, 0);
    guest::call(c, g_base + kCellApply, w, holder, cellp, flags, out, sp);
    guest::call(c, g_base + kStreamEnd, stream, 0, 0, 0, 0, sp);
    guest::call(c, g_base + kStreamFree, stream, 0, 0, 0, 0, sp);
    const double dt = now() - t0;
    const uint16_t after = cell_u16(w, x, y, z);
    NXLOG_I(kTag, "block %s: cell (%d,%d,%d) word 0x%08x record id 0x%x upper %u: cell u16 0x%04x b2 %02x (id 0x%x) -> 0x%04x b2 %02x (id 0x%x) "
                  "out %u, %s, found byte %02x -> %02x, world dirty %u -> %u, %.3f ms",
            why, x, y, z, cell_word(x, y, z), id, upper, before, b2, before & 0x7ff, after, cell_b2(w, x, y, z), after & 0x7ff,
            guest::rd<uint8_t>(out), (after & 0x7ff) == id ? "cell matches the record" : "cell DIFFERS from the record", found0,
            r ? guest::rd<uint8_t>(r + kFoundBit) : 0xff, dirty0, guest::rd<uint8_t>(g_base + layout::kWorldDirty), dt * 1000.0);
}

void log_cells(uint64_t w, const char* when) {
    char line[400];
    int n = 0;
    for (const Cell* set : {g.pillar, g.hole})
        for (int i = 0; i < 2; ++i)
            if (set[i].used)
                n += std::snprintf(line + n, sizeof line - n, " (%d,%d,%d)=0x%04x", set[i].x, set[i].y, set[i].z, cell_u16(w, set[i].x, set[i].y, set[i].z));
    NXLOG_I(kTag, "cells %s:%s", when, n ? line : " none");
}

bool pick_cells(uint64_t w, uint64_t ch) {
    const float px = guest::rd<float>(ch + layout::kPosition), py = guest::rd<float>(ch + layout::kPosition + 4),
                pz = guest::rd<float>(ch + layout::kPosition + 8);
    const int cx = static_cast<int>(std::floor((px + 102400.f) / 100.f)), cz = static_cast<int>(std::floor((pz + 102400.f) / 100.f));
    const int fy = static_cast<int>(std::floor((py + 0.2f) / 100.f));
    NXLOG_I(kTag, "block: player at %.1f %.1f %.1f = cell (%d,%d,%d), cell there 0x%04x, below 0x%04x", px, py, pz, cx, fy, cz,
            cell_u16(w, cx, fy, cz), cell_u16(w, cx, fy - 1, cz));
    // Pillar: two cells right of the player (+x = screen right) over that column's ground.
    const int gx = cx + 2, gy = ground_row(w, gx, fy, cz);
    if (gy < 0) return false;
    const uint16_t gid = cell_u16(w, gx, gy, cz) & 0x7ff;
    NXLOG_I(kTag, "block: pillar column (%d,*,%d): ground row %d id 0x%x natural-table %u, above 0x%04x 0x%04x", gx, cz, gy, gid,
            natural_of(gid), cell_u16(w, gx, gy + 1, cz), cell_u16(w, gx, gy + 2, cz));
    if (natural_of(gid) != 0 || gid == 0 || gid > 0x485) return false;
    g.pillar_id = gid;
    for (int i = 0; i < 2; ++i) g.pillar[i] = {gx, gy + 1 + i, cz, cell_u16(w, gx, gy + 1 + i, cz), cell_b2(w, gx, gy + 1 + i, cz), true};
    // Hole: the ground in front of the player toward the camera (+z), two cells along z (g04a dug at x - 2, hidden by an object).
    for (int i = 0; i < 2; ++i) {
        const int hx = cx, hz = cz + 2 + i, hy = ground_row(w, hx, fy, hz);
        if (hy < 0) continue;
        const uint16_t v = cell_u16(w, hx, hy, hz);
        NXLOG_I(kTag, "block: hole cell (%d,%d,%d) 0x%04x natural-table %u", hx, hy, hz, v, natural_of(v & 0x7ff));
        if (natural_of(v & 0x7ff) == 0 && (v & 0x7ff) != 0) g.hole[i] = {hx, hy, hz, v, cell_b2(w, hx, hy, hz), true};
    }
    return true;
}

void block_step(::Ctx* c, double t) {
    const uint64_t w = world(), ch = me();
    if (!w || !ch) return;
    const double since = t - g.up_since;
    switch (g.phase) {
    case 0:
        if (since < 8.0) return;
        shot("block_before");
        g.phase = 1;
        return;
    case 1:
        if (since < 10.0) return;
        if (!pick_cells(w, ch)) {
            NXLOG_W(kTag, "block: no natural ground beside the player; nothing written");
            g.phase = 99;
            return;
        }
        for (const Cell& p : g.pillar) apply(c, w, p.x, p.y, p.z, g.pillar_id, 0, "place (air -> natural)");
        for (const Cell& h : g.hole)
            if (h.used) apply(c, w, h.x, h.y, h.z, 0, 0, "dig (natural -> air)");
        g.phase = 2;
        g.phase_at = t;
        return;
    case 2:
        if (t - g.phase_at < 0.5) return;
        log_cells(w, "+0.5 s");
        shot("block_after_0_5s");
        g.phase = 3;
        return;
    case 3:
        if (t - g.phase_at < 3.0) return;
        log_cells(w, "+3 s");
        shot("block_after_3s");
        g.phase = 4;
        return;
    case 4:
        if (t - g.phase_at < 6.0) return;
        for (const Cell& p : g.pillar) apply(c, w, p.x, p.y, p.z, cell_u16(w, p.x, p.y, p.z) & 0x7ff, static_cast<uint8_t>(cell_u16(w, p.x, p.y, p.z) >> 11), "same record again");
        for (const Cell& h : g.hole)
            if (h.used) apply(c, w, h.x, h.y, h.z, 0, 0, "same record again");
        g.phase = 5;
        return;
    case 5:
        if (t - g.phase_at < 9.0) return;
        for (const Cell& p : g.pillar) apply(c, w, p.x, p.y, p.z, 0, 0, "revert pillar (natural -> air)");
        for (const Cell& h : g.hole)
            if (h.used) apply(c, w, h.x, h.y, h.z, h.orig & 0x7ff, static_cast<uint8_t>(h.orig >> 11), "revert hole (air -> natural)");
        g.phase = 6;
        return;
    case 6:
        if (t - g.phase_at < 12.0) return;
        log_cells(w, "after revert +3 s");
        shot("block_reverted");
        g.phase = 99;
        return;
    default: return;
    }
}

// ---- saves ----

void save_step(::Ctx* c, double t) {
    const uint64_t s = gm();
    if (!s) return;
    const double since = t - g.up_since;
    const uint32_t step = guest::rd<uint32_t>(s + layout::kStateAutosave);
    const double dt = g.last_frame > 0 ? t - g.last_frame : 0;
    if (!g.asked && since > 7.0 && since < 10.0) {   // the frame times before the ask: the base line
        g.base_sum += dt;
        g.base_n++;
        if (dt > g.base_max_dt) g.base_max_dt = dt;
    }
    if (step != g.step) {
        NXLOG_I(kTag, "autosave step %u -> %u at %+.3f s from the ask (%llu frames in step %u, longest frame %.1f ms; flags 0x%x, job 0x%llx)",
                g.step, step, g.asked ? t - g.ask_at : -1.0, static_cast<unsigned long long>(g.step_frames), g.step, g.step_max_dt * 1000.0,
                guest::rd<uint32_t>(s + layout::kStateAutosaveFlags), static_cast<unsigned long long>(guest::deref(guest::deref(g_base + layout::kSaveManager) + layout::kSaveMgrJob)));
        if (g.asked && step == 0 && !g.saved) {
            g.saved = true;
            g.idle_at = t;
            NXLOG_I(kTag, "autosave: back at idle %.3f s after the ask", t - g.ask_at);
        }
        g.step = step;
        g.step_frames = 0;
        g.step_max_dt = 0;
    }
    g.step_frames++;
    if (dt > g.step_max_dt) g.step_max_dt = dt;
    if (!g.shot0 && since > 8.0) {
        g.shot0 = true;
        shot("save_world");
    }
    if (!g.asked && since > 10.0) {
        g.asked = true;
        g.ask_at = t;
        NXLOG_I(kTag, "autosave now asked: step %u flags 0x%x, frames before: avg %.1f ms max %.1f ms over %llu", step,
                guest::rd<uint32_t>(s + layout::kStateAutosaveFlags), g.base_n ? g.base_sum / g.base_n * 1000.0 : 0.0, g.base_max_dt * 1000.0,
                static_cast<unsigned long long>(g.base_n));
        guest::wr<uint8_t>(g_base + layout::kWorldDirty, 1);
        const char* bk = std::getenv("NXRT_WS_WORLD_BACKUP");   // 1: the third argument (backup) set, for the B00 copy path
        guest::call(c, g_base + layout::kAutosaveNow, s + layout::kStateAutosaveObj, 1, bk && *bk == '1' ? 1 : 0, 0, 0, guest::scratch(c));
    }
    const char* mv = std::getenv("NXRT_WS_WORLD_MOVE");
    if (mv && g.saved && !g.moved && t - g.idle_at > 5.0) {
        g.moved = true;
        const unsigned stage = static_cast<unsigned>(std::atoi(mv));
        const uint32_t phase = guest::rd<uint32_t>(s + layout::kTripRecord);
        NXLOG_I(kTag, "area move: 0xbd5a0(rec, stage %u, 0, 1, 0, 0) from stage %u, record phase %u", stage, guest::rd<uint8_t>(s + layout::kStateStage), phase);
        if (phase >= layout::kTripRecordReady)
            guest::call_n<8>(c, g_base + kMoveByStage, {s + layout::kTripRecord, stage, 0, 1, 0, 0, 0, 0}, guest::scratch(c));
        NXLOG_I(kTag, "area move: record phase now %u", guest::rd<uint32_t>(s + layout::kTripRecord));
    }
    if (g.moved && g.loads > 0 && !g.move_shot && since > 8.0) {
        g.move_shot = true;
        shot("after_move");
    }
}

void frame(bool in_game, double, play::GameFrame*) { g_in_game.store(in_game, std::memory_order_relaxed); }

void game_frame(::Ctx* c) {
    if (g_mode == Mode::Off) return;
    ++g.frames;
    const double t = now();
    const bool in_game = g_in_game.load(std::memory_order_relaxed);
    const uint64_t s = gm();
    if (in_game && !g.up) {
        g.up = true;
        g.up_since = t;
        NXLOG_I(kTag, "in_game up (load %u): stage %u, GM+0x18..0x27 %08x %08x %08x %08x", g.loads, s ? guest::rd<uint8_t>(s + layout::kStateStage) : 0u,
                s ? guest::rd<uint32_t>(s + 0x18) : 0u, s ? guest::rd<uint32_t>(s + 0x1c) : 0u, s ? guest::rd<uint32_t>(s + 0x20) : 0u,
                s ? guest::rd<uint32_t>(s + 0x24) : 0u);
    } else if (!in_game && g.up) {
        g.up = false;
        ++g.loads;
        NXLOG_I(kTag, "in_game dropped (load %u)", g.loads);
    }
    if (g.up) {
        if (g_mode == Mode::Save) save_step(c, t);
        else if (g_mode == Mode::Block) block_step(c, t);
    }
    g.last_frame = t;
    if (t >= g.next_log) {
        g.next_log = t + 1.0;
        const uint64_t ch = me();
        NXLOG_I(kTag, "tick: in_game %d stage %u pos %.1f %.1f %.1f autosave step %u flags 0x%x dirty %u frames %llu", in_game ? 1 : 0,
                s ? guest::rd<uint8_t>(s + layout::kStateStage) : 0u, ch ? guest::rd<float>(ch + layout::kPosition) : 0.f,
                ch ? guest::rd<float>(ch + layout::kPosition + 4) : 0.f, ch ? guest::rd<float>(ch + layout::kPosition + 8) : 0.f,
                s ? guest::rd<uint32_t>(s + layout::kStateAutosave) : 0u, s ? guest::rd<uint32_t>(s + layout::kStateAutosaveFlags) : 0u,
                guest::rd<uint8_t>(g_base + layout::kWorldDirty), static_cast<unsigned long long>(g.frames));
    }
}

void install(const FeatureInstall& in) {
    const char* v = std::getenv("NXRT_WS_WORLD");
    g_mode = !v ? Mode::Off : std::strcmp(v, "save") == 0 ? Mode::Save : std::strcmp(v, "block") == 0 ? Mode::Block : Mode::Off;
    g_base = in.base;
    g = State{};
    if (g_mode != Mode::Off) NXLOG_I(kTag, "world-server world probe on: %s", v);
}

void remove() { g_mode = Mode::Off; }

}  // namespace

const Feature kWsWorldProbeFeature = {.name = "ws_world_probe", .install = &install, .remove = &remove, .frame = &frame, .game_frame = &game_frame};

}  // namespace nxrt::games::pkp
