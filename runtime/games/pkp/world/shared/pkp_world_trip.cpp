// SPDX-License-Identifier: GPL-3.0-or-later
// World server mode: the game's area move (pkp_world_trip.h).
#include "world/shared/pkp_world_trip.h"

#include <chrono>
#include <cstdio>

#include "core/pkp_guest.h"
#include "core/pkp_hook_set.h"
#include "core/pkp_layout.h"
#include "nxrt/log.h"
#include "world/proto/pkp_world_proto.h"
#include "world/shared/pkp_world_dream.h"

namespace nxrt::games::pkp::world::trip {
namespace {

using proto::kTag;
namespace L = layout;

uint64_t g_base = 0;
const char* g_who = "";
bool g_replay = false;          // game thread: inside file()'s filer call
// The progress hooks' last states (game thread): a line per change only, they run every frame of a move.
uint32_t g_leave_state = 0xffffffffu, g_loader_state = 0xffffffffu;
uint64_t g_leave_seq = 0, g_loader = 0;
double g_leave_since = 0, g_loader_since = 0;

double now_s() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

uint64_t save_root(uint64_t base) {
    const uint64_t r = guest::rd<uint64_t>(base + L::kSaveRoot);
    return guest::ok(r + L::kVisitedBits, 4) ? r : 0;
}

uint32_t visited_word(uint64_t base) {
    const uint64_t r = save_root(base);
    return r ? guest::rd<uint32_t>(r + L::kVisitedBits) : 0;
}

int on_leave_step(::Ctx* c, uint64_t, void*) {
    const uint64_t seq = c->x[0];
    if (!g_base || !guest::ok(seq + L::kStepState, 4)) return 0;
    const uint32_t s = guest::rd<uint32_t>(seq + L::kStepState);
    if (s == g_leave_state && seq == g_leave_seq) return 0;
    const double t = now_s();
    NXLOG_I(kTag, "%s trip: leave sequence 0x%llx state %u -> %u (%.2f s in the last; stage %d, record phase 0x%x, load kind %u)", g_who,
            static_cast<unsigned long long>(seq), g_leave_state, s, g_leave_since ? t - g_leave_since : 0.0, stage(g_base), phase(g_base),
            game_state(g_base) ? guest::rd<uint32_t>(game_state(g_base) + L::kStateLoadKind) : 0);
    g_leave_state = s;
    g_leave_seq = seq;
    g_leave_since = t;
    return 0;
}

int on_loader_step(::Ctx* c, uint64_t, void*) {
    const uint64_t ld = c->x[0];
    if (!g_base || !guest::ok(ld + L::kStepState, 4)) return 0;
    const uint32_t s = guest::rd<uint32_t>(ld + L::kStepState);
    const double t = now_s();
    if (s == g_loader_state && ld == g_loader) {
        static double g_stall_log_s = 0;
        if ((s == 22 || s == 27) && g_loader_since && t - g_loader_since >= 4.0 && t - g_stall_log_s >= 5.0) {
            g_stall_log_s = t;
            const uint64_t gm = game_state(g_base);
            const uint64_t world = guest::deref(g_base + L::kWorld);
            const float prog =
                (world && guest::ok(world + L::kWorldMeshProgress, 4)) ? guest::rd<float>(world + L::kWorldMeshProgress) : -1.0f;
            const uint32_t gen_done =
                (world && guest::ok(world + L::kWorldGenDone, 4)) ? guest::rd<uint32_t>(world + L::kWorldGenDone) : 0xffffffffu;
            const uint64_t st = dream::island_state_ptr(g_base);
            const uint32_t d_ph = st ? guest::rd<uint32_t>(st + L::kDreamStatePhase) : 0xffffffffu;
            const uint32_t d_lv = st ? guest::rd<uint32_t>(st + L::kDreamStateLeavePhase) : 0xffffffffu;
            const uint8_t d_fl = st ? guest::rd<uint8_t>(st + L::kDreamStateThemed) : 0xff;
            const uint8_t gm10 = (gm && guest::ok(gm + L::kGmDreamFlags, 1)) ? guest::rd<uint8_t>(gm + L::kGmDreamFlags) : 0xff;
            const uint8_t gm41 = (gm && guest::ok(gm + L::kGmDreamOffline, 1)) ? guest::rd<uint8_t>(gm + L::kGmDreamOffline) : 0xff;
            NXLOG_I(kTag, "%s trip: loader state %u stall %.1fs (stage %d, mesh_prog %.3f, gen_done %u, GM+0x10 0x%x, GM+0x41 %u, dream phase %u leave %u flag %u)",
                    g_who, s, t - g_loader_since, stage(g_base), prog, gen_done, gm10, gm41, d_ph, d_lv, d_fl);
        }
        return 0;
    }
    NXLOG_I(kTag, "%s trip: stage loader 0x%llx state %u -> %u (%.2f s in the last; stage %d, load kind %u, visited bits 0x%08x)", g_who,
            static_cast<unsigned long long>(ld), g_loader_state, s, g_loader_since ? t - g_loader_since : 0.0, stage(g_base),
            game_state(g_base) ? guest::rd<uint32_t>(game_state(g_base) + L::kStateLoadKind) : 0, visited_word(g_base));
    if (s == 11 && stage(g_base) == L::kStageDreamOffline) {
        if (dream::apply_pending_enter(g_base, g_who))
            NXLOG_I(kTag, "%s trip: applied pending Dream Island state at loader state 11 (right before 0xb2748)", g_who);
    }
    if (s == L::kLoaderSettled) {
        const uint64_t gm = game_state(g_base);
        const uint8_t arrive_home = gm && guest::ok(gm + L::kStateArriveHome, 1) ? guest::rd<uint8_t>(gm + L::kStateArriveHome) : 0;
        const uint64_t r = save_root(g_base);
        const uint16_t home_room = r && guest::ok(r + L::kHomeRecord, 8) ? guest::rd<uint16_t>(r + L::kHomeRecord) : 0;
        const uint32_t home_flag = r && guest::ok(r + L::kHomeRecord, 8) ? guest::rd<uint32_t>(r + L::kHomeRecord + 4) : 0;
        NXLOG_I(kTag, "%s trip: arrival settled (stage %d, arrive_home %u [%s], home_record room=%u flag=%u)", g_who, stage(g_base),
                arrive_home, arrive_home ? "home-return/0xeb2" : "area-entrance", home_room, home_flag);
    }
    g_loader_state = s;
    g_loader = ld;
    g_loader_since = t;
    return 0;
}

int on_visited_writer(::Ctx*, uint64_t, void*) {
    if (!g_base) return 0;
    NXLOG_I(kTag, "%s trip: the loader's visited-bit writer runs (stage %d, visited bits 0x%08x before)", g_who, stage(g_base),
            visited_word(g_base));
    return 0;
}

}  // namespace

std::string describe(const Move& m) {
    char b[160];
    if (m.filer == Filer::ByIndex)
        std::snprintf(b, sizeof b, "by index %u (stage %u) w2 %u", m.index, m.stage, m.w[0]);
    else
        std::snprintf(b, sizeof b, "by stage %u w2..w5 %u %u %u %u", m.stage, m.w[0], m.w[1], m.w[2], m.w[3]);
    return b;
}

void install(HookSet& hooks, uint64_t base, const char* who) {
    g_base = base;
    g_who = who;
    hooks.add_entry(base + L::kLeaveStep, &on_leave_step);
    hooks.add_entry(base + L::kLoaderStep, &on_loader_step);
    hooks.add_entry(base + L::kVisitedWriter, &on_visited_writer);
}

void reset() {
    g_base = 0;
    g_replay = false;
    g_leave_state = g_loader_state = 0xffffffffu;
    g_leave_seq = g_loader = 0;
    g_leave_since = g_loader_since = 0;
}

uint64_t game_state(uint64_t base) {
    const uint64_t gm = guest::rd<uint64_t>(base + L::kGameState);
    return guest::ok(gm, L::kTripRecord + 4) ? gm : 0;
}

int stage(uint64_t base) {
    const uint64_t gm = game_state(base);
    return gm ? guest::rd<uint8_t>(gm + L::kStateStage) : -1;
}

uint32_t phase(uint64_t base) {
    const uint64_t gm = game_state(base);
    return gm ? guest::rd<uint32_t>(gm + L::kTripRecord) : 0;
}

bool idle(uint64_t base, std::string* why) {
    std::string w;
    if (!game_state(base))
        w = "no game state";
    else if (phase(base) < L::kTripRecordReady)
        w = "the trip record is busy (phase " + std::to_string(phase(base)) + ")";
    else if (g_loader_state == 0xffffffffu || g_loader_state < L::kLoaderSettled)
        w = "the stage loader is still entering the stage (state " +
            (g_loader_state == 0xffffffffu ? std::string("none seen") : std::to_string(g_loader_state)) + ")";
    if (why) *why = w;
    return w.empty();
}

uint32_t loader_state() { return g_loader_state; }

bool visited(uint64_t base, uint8_t stage) {
    const uint64_t r = save_root(base);
    return r && stage <= kMaxStage && (guest::rd<uint8_t>(r + L::kVisitedBits + (stage >> 3)) >> (stage & 7)) & 1;
}

void set_visited(uint64_t base, uint8_t stage, const char* why) {
    const uint64_t r = save_root(base);
    if (!r || stage > kMaxStage) return;
    const uint32_t before = visited_word(base);
    const uint64_t a = r + L::kVisitedBits + (stage >> 3);
    guest::wr<uint8_t>(a, static_cast<uint8_t>(guest::rd<uint8_t>(a) | (1u << (stage & 7))));
    NXLOG_I(kTag, "%s trip: visited bit of stage %u set (%s): visited bits 0x%08x -> 0x%08x", g_who, stage, why, before, visited_word(base));
}

bool dream_island_caller(uint64_t base, uint64_t lr) {
    return lr == base + L::kDreamIslandMoveRet0 || lr == base + L::kDreamIslandMoveRet1 || lr == base + L::kDreamIslandMoveRet2;
}

uint8_t index_stage(::Ctx* c, uint64_t base, uint32_t index) {
    if (index > kMaxStage) return 0;
    const uint8_t s = static_cast<uint8_t>(guest::call(c, base + L::kIndexStage, index, 0, 0, 0, 0, guest::scratch(c)));
    return s <= kMaxStage ? s : 0;
}

uint8_t gate_stage(::Ctx* c, uint64_t base, uint64_t trigger, uint32_t* index) {
    const uint64_t rm = guest::rd<uint64_t>(base + L::kRoomManager);
    if (!guest::ok(rm, 8) || !guest::ok(trigger + L::kTriggerKey, 6)) return 0;
    const uint64_t sp = guest::scratch(c);
    guest::wr<uint32_t>(sp + 0x10, guest::rd<uint32_t>(trigger + L::kTriggerKey));
    guest::wr<uint16_t>(sp + 0x14, guest::rd<uint16_t>(trigger + L::kTriggerKey + 4));
    const uint64_t door = guest::call(c, base + L::kRoomFind, rm, sp + 0x10, 0, 0, 0, sp);
    if (!guest::ok(door, 8) || !guest::ok(door + L::kDoorGate, 1)) return 0;
    const uint64_t vt = guest::rd<uint64_t>(door);
    if (!vt || !guest::ok(vt + L::kDoorVtIsAreaGate, 8)) return 0;
    const uint64_t is_gate_fn = guest::rd<uint64_t>(vt + L::kDoorVtIsAreaGate);
    if (!is_gate_fn || !(guest::call(c, is_gate_fn, door, 0, 0, 0, 0, sp) & 1u)) return 0;
    const int8_t gate = guest::rd<int8_t>(door + L::kDoorGate);
    if (gate < 0 || gate > static_cast<int8_t>(kMaxStage)) return 0;
    *index = static_cast<uint8_t>(guest::call(c, base + L::kGateIndex, static_cast<uint8_t>(gate), 0, 0, 0, 0, sp));
    return index_stage(c, base, *index);
}

uint32_t map_flag(::Ctx* c, uint64_t base, uint8_t stage) {
    if (stage != L::kPaletteTown) return 0;
    if (!(guest::call(c, base + L::kPaletteAsk, 0, 0, 0, 0, 0, guest::scratch(c)) & 1)) return 0;
    const uint64_t p = guest::rd<uint64_t>(base + L::kFlagRoot);
    if (!guest::ok(p, 8)) return 0;
    const uint64_t r = guest::rd<uint64_t>(p);
    return guest::ok(r + L::kPaletteFlag, 1) ? (guest::rd<uint8_t>(r + L::kPaletteFlag) >> 1) & 1 : 0;
}

bool file(::Ctx* c, uint64_t base, const Move& m, std::string* why) {
    const uint64_t gm = game_state(base);
    if (!gm) {
        *why = "no game state";
        return false;
    }
    const uint32_t before = guest::rd<uint32_t>(gm + L::kTripRecord);
    if (!idle(base, why)) return false;
    const uint64_t rec = gm + L::kTripRecord;
    const uint64_t r = save_root(base);
    const uint16_t home_room = r && guest::ok(r + L::kHomeRecord, 8) ? guest::rd<uint16_t>(r + L::kHomeRecord) : 0;
    const uint32_t home_flag = r && guest::ok(r + L::kHomeRecord, 8) ? guest::rd<uint32_t>(r + L::kHomeRecord + 4) : 0;
    const bool has_home = home_room != 0 || home_flag != 0;
    // H11: kMoveByStage w3 = 1 sets GM+0x38 = 1 ("Return Home": 0xb3480 -> 0x4e7c40 + loader 0x24316c -> event 0xeb2),
    // which shows "Your home could not be found" when R+0xa316a0 is empty. Keep w3 = 1 when a home record exists,
    // and clear w3 -> 0 when there is no home so the player arrives cleanly at the area entrance without event 0xeb2.
    uint32_t w3 = m.w[1];
    if (m.filer == Filer::ByStage && w3 != 0 && !has_home) {
        NXLOG_I(kTag, "%s trip: normalizing w3 %u -> 0 (no home in R+0xa316a0: room=0 flag=0; skipping event 0xeb2)", g_who, w3);
        w3 = 0;
    }
    g_replay = true;
    if (m.filer == Filer::ByIndex)
        guest::call(c, base + L::kMoveByIndex, rec, m.index, m.w[0], 0, 0, guest::scratch(c));
    else
        // 3.0.0's filer takes w6/w7 too; every game caller passes 0
        guest::call_n<8>(c, base + L::kMoveByStage, {rec, m.stage, m.w[0], w3, m.w[2], m.w[3], 0, 0}, guest::scratch(c));
    g_replay = false;
    const uint32_t after = guest::rd<uint32_t>(gm + L::kTripRecord);
    NXLOG_I(kTag, "%s trip: filed %s (w3=%u [%s], home_record room=%u flag=%u) from stage %d (visited bit of stage %u: %d): record phase 0x%x -> 0x%x",
            g_who, describe(m).c_str(), w3, w3 ? "home-return" : "area-entrance", home_room, home_flag, stage(base), m.stage,
            visited(base, m.stage) ? 1 : 0, before, after);
    if (after >= L::kTripRecordReady) {
        *why = "the filer refused it (the record stayed idle)";
        return false;
    }
    return true;
}

bool replaying() { return g_replay; }

}  // namespace nxrt::games::pkp::world::trip
