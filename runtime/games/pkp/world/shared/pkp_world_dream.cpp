// SPDX-License-Identifier: GPL-3.0-or-later
// World server mode (H8): Dream Island state and guest calls (pkp_world_dream.h).
#include "world/shared/pkp_world_dream.h"

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>

#include "core/pkp_guest.h"
#include "core/pkp_layout.h"
#include "nxrt/log.h"
#include "world/proto/pkp_world_proto.h"
#include "world/shared/pkp_world_trip.h"

namespace nxrt::games::pkp::world::dream {
namespace {

using proto::kTag;
namespace L = layout;

constexpr uint8_t kMagic[4] = {'P', 'K', 'P', 'D'};
constexpr uint16_t kSidecarVersion = 1;

bool g_replay = false;
bool g_has_pending_enter = false;
State g_pending_enter;

uint64_t gen_obj(uint64_t base) {
    const uint64_t gm = trip::game_state(base);
    if (!gm) return 0;
    const uint64_t g = guest::rd<uint64_t>(gm + L::kDreamGenObj);
    return guest::ok(g + L::kDreamGenSeed, 8) ? g : 0;
}

uint64_t save_root(uint64_t base) {
    const uint64_t r = guest::rd<uint64_t>(base + L::kSaveRoot);
    return guest::ok(r + L::kDreamReturnStage, 1) ? r : 0;
}

}  // namespace

std::string describe(const State& s) {
    char b[160];
    std::snprintf(b, sizeof b, "seed 0x%08x theme %u themed %u param %u scale %.2f return stage %u", s.seed, s.theme, s.themed, s.param, s.scale,
                  s.return_stage);
    return b;
}

bool active(uint64_t base) {
    if (!base) return false;
    const int stg = trip::stage(base);
    if (stg == L::kStageDreamIsland) return true;
    if (stg != L::kStageDreamOffline) return false;
    const uint64_t gm = trip::game_state(base);
    return gm && (guest::rd<uint8_t>(gm + L::kGmDreamFlags) & 1u) != 0;
}

uint64_t island_state_ptr(uint64_t base) {
    const uint64_t root = guest::rd<uint64_t>(base + L::kDreamStateRoot);
    if (!guest::ok(root, 8)) return 0;
    const uint64_t obj = guest::rd<uint64_t>(root);
    const uint64_t st = obj ? obj + L::kDreamStateOffset : 0;
    return st && guest::ok(st, L::kDreamStateTarget + 1) ? st : 0;
}

uint8_t read_return_stage(uint64_t base) {
    const uint64_t r = save_root(base);
    if (!r) {
        NXLOG_W(kTag, "dream: read_return_stage: save root unavailable, falling back to stage 1");
        return 1;
    }
    const uint8_t s = guest::rd<uint8_t>(r + L::kDreamReturnStage);
    if (s >= 1 && s <= trip::kMaxStage && s != L::kStageDreamIsland) return s;
    NXLOG_W(kTag, "dream: R+0x%llx return stage %u is out of range (1..%u, != 0xb): falling back to stage 1",
            static_cast<unsigned long long>(L::kDreamReturnStage), s, trip::kMaxStage);
    return 1;
}

void write_return_stage(uint64_t base, uint8_t stage) {
    const uint64_t r = save_root(base);
    if (!r || stage < 1 || stage > trip::kMaxStage || stage == L::kStageDreamIsland) return;
    guest::wr<uint8_t>(r + L::kDreamReturnStage, stage);
}

bool read_memory(uint64_t base, State* out) {
    const uint64_t g = gen_obj(base);
    const uint64_t st = island_state_ptr(base);
    if (!g && !st) return false;
    State s;
    if (g) {
        s.seed = guest::rd<uint32_t>(g + L::kDreamGenSeed);
        s.theme = guest::rd<uint16_t>(g + L::kDreamGenTheme);
        s.themed = guest::rd<uint8_t>(g + L::kDreamGenThemed);
    }
    if (st) {
        s.param = guest::rd<uint16_t>(st + L::kDreamStateParam);
        s.scale = guest::rd<float>(st + L::kDreamStateScale);
        if (!s.themed) s.themed = guest::rd<uint8_t>(st + L::kDreamStateThemed);
    }
    s.return_stage = read_return_stage(base);
    *out = s;
    return true;
}

bool apply_memory(uint64_t base, const State& s, const char* who) {
    const uint64_t g = gen_obj(base);
    const uint64_t st = island_state_ptr(base);
    if (g) {
        guest::wr<uint32_t>(g + L::kDreamGenSeed, s.seed);
        guest::wr<uint16_t>(g + L::kDreamGenTheme, s.theme);
        guest::wr<uint8_t>(g + L::kDreamGenThemed, s.themed ? 1 : 0);
    }
    if (st) {
        guest::wr<uint16_t>(st + L::kDreamStateParam, s.param);
        guest::wr<float>(st + L::kDreamStateScale, s.scale > 0.0f ? s.scale : 1.0f);
        // 0xb2748 (loader state 11) gates 0x99cac0 on *(islandState + 0x1dc) != 0 unconditionally (even for unthemed islands).
        guest::wr<uint8_t>(st + L::kDreamStateThemed, 1);
        // islandState + 0x1f0 is the return stage (populated from R + 0x7416da by 0x99fc9c), not 0xb (#1270).
        guest::wr<uint8_t>(st + L::kDreamStateTarget, s.return_stage ? s.return_stage : 1);
    }
    write_return_stage(base, s.return_stage);
    // #1270: 0x99a988 gates 0x99ae98 on function flag 0x1d (R + 0x4a26a8 bit 29). Ensure it is set so early-game saves / console
    // dream enters don't stall at loader state 22 waiting on 0x99ae98 to enable chunk meshing.
    if (const uint64_t r = save_root(base); r && guest::ok(r + 0x4aebacull + (0x1du >> 3), 1)) {
        const uint64_t faddr = r + 0x4aebacull + (0x1du >> 3);
        const uint8_t cur = guest::rd<uint8_t>(faddr);
        if ((cur & (1u << (0x1du & 7))) == 0) {
            guest::wr<uint8_t>(faddr, static_cast<uint8_t>(cur | (1u << (0x1du & 7))));
            NXLOG_I(kTag, "%s dream: set function flag 0x1d (R+0x4a26ab 0x%02x -> 0x%02x)", who, cur, cur | (1u << (0x1du & 7)));
        }
    }
    NXLOG_I(kTag, "%s dream: applied state to memory (%s; gen %d state %d)", who, describe(s).c_str(), g ? 1 : 0, st ? 1 : 0);
    return g != 0 || st != 0;
}

void clear_phases(uint64_t base) {
    const uint64_t st = island_state_ptr(base);
    if (!st) return;
    guest::wr<uint32_t>(st + L::kDreamStatePhase, 0);
    guest::wr<uint32_t>(st + L::kDreamStateLeavePhase, 0);
    guest::wr<uint8_t>(st + L::kDreamStateThemed, 0);
}

std::vector<uint8_t> encode_sidecar(const State& s) {
    proto::Writer w;
    w.bytes(kMagic, 4).u16(kSidecarVersion).u32(s.seed).u16(s.theme).u8(s.themed).u16(s.param).f32(s.scale).u8(s.return_stage);
    return std::move(w.b);
}

bool decode_sidecar(const uint8_t* data, size_t n, State* out, std::string* why) {
    proto::Reader r(data, n);
    uint8_t m[4] = {};
    r.bytes(m, 4);
    const uint16_t ver = r.u16();
    State s;
    s.seed = r.u32();
    s.theme = r.u16();
    s.themed = r.u8();
    s.param = r.u16();
    s.scale = r.f32();
    s.return_stage = r.u8();
    if (!r.done() || std::memcmp(m, kMagic, 4) != 0 || ver != kSidecarVersion) {
        if (why) *why = "invalid dream state sidecar (len " + std::to_string(n) + ", ver " + std::to_string(ver) + ")";
        return false;
    }
    if (s.return_stage < 1 || s.return_stage > trip::kMaxStage || s.return_stage == L::kStageDreamIsland) s.return_stage = 1;
    *out = s;
    return true;
}

bool save_disk(const std::string& world_dir, const State& s) {
    if (world_dir.empty()) return false;
    std::error_code ec;
    const std::filesystem::path p = std::filesystem::path(world_dir) / kDiskRelPath;
    std::filesystem::create_directories(p.parent_path(), ec);
    std::ofstream f(p, std::ios::binary | std::ios::trunc);
    if (!f) return false;
    const std::vector<uint8_t> b = encode_sidecar(s);
    f.write(reinterpret_cast<const char*>(b.data()), static_cast<std::streamsize>(b.size()));
    const bool ok = f.good();
    NXLOG_I(kTag, "server dream: saved %s (%zu bytes, %s, ok %d)", p.string().c_str(), b.size(), describe(s).c_str(), ok ? 1 : 0);
    return ok;
}

bool load_disk(const std::string& world_dir, State* out) {
    if (world_dir.empty()) return false;
    const std::filesystem::path p = std::filesystem::path(world_dir) / kDiskRelPath;
    std::ifstream f(p, std::ios::binary);
    if (!f) return false;
    const std::vector<uint8_t> b((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    std::string why;
    if (!decode_sidecar(b.data(), b.size(), out, &why)) {
        NXLOG_W(kTag, "server dream: failed to load %s: %s", p.string().c_str(), why.c_str());
        return false;
    }
    NXLOG_I(kTag, "server dream: loaded %s (%s)", p.string().c_str(), describe(*out).c_str());
    return true;
}

void remove_disk(const std::string& world_dir) {
    if (world_dir.empty()) return;
    std::error_code ec;
    const std::filesystem::path p = std::filesystem::path(world_dir) / kDiskRelPath;
    if (std::filesystem::remove(p, ec)) NXLOG_I(kTag, "server dream: removed %s (left Dream Island)", p.string().c_str());
}

void set_pending_enter(const State& s) {
    g_pending_enter = s;
    g_has_pending_enter = true;
}

void clear_pending_enter() { g_has_pending_enter = false; }

bool apply_pending_enter(uint64_t base, const char* who) {
    if (!g_has_pending_enter) return false;
    g_has_pending_enter = false;
    return apply_memory(base, g_pending_enter, who);
}

bool enter(::Ctx* c, uint64_t base, uint8_t requester, const State& s, std::string* why) {
    const uint64_t st = island_state_ptr(base);
    if (!st) {
        if (why) *why = "Dream Island state object is null";
        return false;
    }
    write_return_stage(base, s.return_stage);
    const uint32_t seed = s.seed ? s.seed : 1u;
    const float prev_s0 = c->v[0].f[0];
    c->v[0].f[0] = s.scale > 0.0f ? s.scale : 1.0f;
    // The replay runs on the server for everyone: the requester must be this process's own member index, or 0x99cac0 undoes the
    // enter (island phase 0). The asked requester stays in the logs only.
    const uint32_t own = static_cast<uint32_t>(guest::call(c, base + L::kOwnMemberIndexFn, 0) & 0xffu);
    NXLOG_I(kTag, "server dream: enter replay for requester %u runs as this process's own member index %u", requester, own);
    g_replay = true;
    guest::call_n<6>(c, base + L::kDreamIslandEnter,
                     {st, own, seed, s.theme ? s.theme : 1u, s.themed ? 1u : 0u, s.param}, guest::scratch(c));
    g_replay = false;
    c->v[0].f[0] = prev_s0;
    const uint32_t phase = guest::rd<uint32_t>(st + L::kDreamStatePhase);
    NXLOG_I(kTag, "server dream: called kDreamIslandEnter (requester %u, %s): island phase -> %u", requester, describe(s).c_str(), phase);
    if (phase == 0 || phase == 0x11) {
        if (why) *why = "kDreamIslandEnter refused it (island phase " + std::to_string(phase) + ")";
        return false;
    }
    return true;
}

bool replaying() { return g_replay; }

}  // namespace nxrt::games::pkp::world::dream
