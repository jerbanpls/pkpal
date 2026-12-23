// SPDX-License-Identifier: GPL-3.0-or-later
// Test tool (pkp_ws_batch_probe.h): world-server P2d runtime batch. Off unless env NXRT_WS_BATCH names modes (comma list). U = the first
// time a stage is up (players::world_up). Results in modding-docs world-server/re/RUNTIME-BATCH1.md.
//   growth   (solo) A: phases of NXRT_WS_BATCH_PHASE s (default 90) from U+30: base, skip 0x1ef1c0, skip 0x1e5c48, skip 0x1f7ce0, base
//            (entry hook returning at once). Every 10 s the save tree (common R+0x10, stage R+0x7419b0) is compared with the last copy:
//            changed ranges logged (R offsets), and the crop growth block m_growupSaveData (R+0xa3afb8, 0x8020) on its own.
//            NXRT_WS_BATCH_SKIPALL=1 skips all three in every phase (with a clock offset just before 05:00: the daily reset 0x1facd4).
//   mask     (client) B: once logic off is on (+10 s), phases of NXRT_WS_BATCH_PHASE s (default 25): base, then GM+0x8c bit b held clear
//            for b in 0 16 6 19 4 18 20 26 27 28 5, bit 31 held set, base. Per phase: the save-tree ranges that changed, resident action
//            starts by id and caller, a shot at the end.
//   actions  (any) resident action starts (StartAction 0x27da60 at its record midhook 0x27e5d8: w28 = id, x19 = action component):
//            id, chara, the two callers above it (frame records), counted; on with mask.
//   areas    (solo) C / R11-A: at U+20 the visited bits R+0x98 and the stage are logged; the target NXRT_WS_BATCH_STAGE (hex; default
//            the first unvisited of 1..0x1f other than 0xb, 0x11) is filed through 0xbd5a0(rec, stage, 0, 1, 0, 0) (the map's call);
//            NXRT_WS_BATCH_PRESET=1 sets its visited bit first. The load job 0x5a8748 and the trip act 0xbcde0 log GM+0x18..0x24.
//            25 s after the new stage is up: shot, bits; NXRT_WS_BATCH_RETURN=1 files the move home (R+0xa4), then quits 25 s after.
//   leave    (client) R10-A: 20 s after logic off is on, the Save and Quit tail with no save: GM+0x78 = {2, 0, 0, -1 kind, 0xffff},
//            0x113b460(TM, 4). Stage down / up, load jobs and shots are logged.
//   churn    (server) at U+NXRT_WS_BATCH_CHURN_S (default 120) and 45 s later: the resident nearest PM slot 1 (else 0) is removed with the
//            game's removal and spawned again 8 s later with the game's spawn (world/shared/pkp_world_residents.h).
#include "test/pkp_ws_batch_probe.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <map>
#include <mutex>
#include <string>
#include <vector>

#include "core/pkp_guest.h"
#include "core/pkp_layout.h"
#include "nxrt/log.h"
#include "nxrt/play.h"
#include "nxrt/qpc.h"
#include "nxrt/screenshot.h"
#include "world/shared/pkp_world_players.h"
#include "world/shared/pkp_world_residents.h"

namespace nxrt::games::pkp {
namespace {

namespace L = layout;
namespace wp = world::players;
namespace wr = world::residents;
constexpr const char* kTag = "wsbatch";
constexpr uint64_t kGrowA = M(0x1fc528), kGrowB = M(0x205aa0), kGrowC = M(0x20e5e0);
constexpr uint64_t kActionRecord = M(0x2a54f8), kLoadJob = M(0x610d48), kTripActFn = M(0xc7320), kTripFile = M(0xc7ae0);
constexpr uint64_t kTripMgr = M(0x36e3de0), kSubmitScene = M(0x1281800);
constexpr uint64_t kMask = 0xac, kVisited = 0x98, kHome = 0xa4, kQuitReq = 0x98;
constexpr uint64_t kCommonOff = 0x10, kCommonLen = 0x470ced, kStageOff = 0x75fad0,
                   kStageLen = 0xca1460, kGrowOff = 0xa5a098, kGrowLen = 0x8020;
constexpr uint64_t kActionObj = 0x19d8;

bool g_on = false;
uint64_t g_base = 0;
bool m_growth = false, m_mask = false, m_actions = false, m_areas = false, m_leave = false, m_churn = false;
double g_phase_s = 0;
std::atomic<uint64_t> g_skip{0};
std::atomic<uint64_t> g_skipped{0};

double now() { return static_cast<double>(qpc::ticks()) / static_cast<double>(qpc::freq()); }
uint64_t gm() { const uint64_t g = guest::deref(g_base + L::kGameState); return guest::ok(g, 0x43c4e0ull) ? g : 0; }
uint64_t root() { const uint64_t r = guest::deref(g_base + L::kSaveRoot); return guest::ok(r, kStageOff + kStageLen) ? r : 0; }
bool env_on(const char* n) { const char* v = std::getenv(n); return v && *v && *v != '0'; }

void shot(const std::string& name) {
    const char* out = std::getenv("NXRT_TEST_OUT");
    if (!out) return;
    std::error_code ec;
    const std::filesystem::path dir = std::filesystem::path(out) / "shots";
    std::filesystem::create_directories(dir, ec);
    const std::string p = (dir / ("wsb_" + name + ".png")).string();
    NXLOG_I(kTag, "shot %s (%s)", name.c_str(), screenshot::request(p.c_str(), true) ? "requested" : "FAILED");
}

// ---- save tree diff ----
struct Region {
    const char* name;
    uint64_t off, len;
    std::vector<uint8_t> copy;
};
Region g_reg[3] = {{"common", kCommonOff, kCommonLen, {}}, {"stage", kStageOff, kStageLen, {}}, {"growup", kGrowOff, kGrowLen, {}}};

void diff_take(Region& rg, uint64_t r) { rg.copy.assign(reinterpret_cast<const uint8_t*>(r + rg.off), reinterpret_cast<const uint8_t*>(r + rg.off + rg.len)); }

// Changed ranges of rg against its copy (gaps < 32 merged), logged (first 60 by address), then the copy refreshed. Returns changed bytes.
uint64_t diff_log(Region& rg, uint64_t r, const char* when) {
    const uint8_t* now_b = reinterpret_cast<const uint8_t*>(r + rg.off);
    if (rg.copy.size() != rg.len) {
        diff_take(rg, r);
        return 0;
    }
    struct Rng {
        uint64_t a, b;
        uint64_t n;
    };
    std::vector<Rng> rs;
    uint64_t total = 0;
    for (uint64_t i = 0; i < rg.len;) {
        if (i + 8 <= rg.len && std::memcmp(now_b + i, rg.copy.data() + i, 8) == 0) {
            i += 8;
            continue;
        }
        if (now_b[i] == rg.copy[i]) {
            ++i;
            continue;
        }
        ++total;
        if (!rs.empty() && i - rs.back().b < 32) {
            rs.back().b = i + 1;
            ++rs.back().n;
        } else {
            rs.push_back({i, i + 1, 1});
        }
        ++i;
    }
    NXLOG_I(kTag, "diff %s %s: %llu bytes changed in %zu ranges", when, rg.name, static_cast<unsigned long long>(total), rs.size());
    std::string line;
    size_t shown = 0;
    for (const Rng& x : rs) {
        if (shown++ >= 60) break;
        char t[64];
        std::snprintf(t, sizeof t, " R+%llx..+%llx(%llu)", static_cast<unsigned long long>(rg.off + x.a), static_cast<unsigned long long>(x.b - x.a),
                      static_cast<unsigned long long>(x.n));
        line += t;
        if (line.size() > 900) {
            NXLOG_I(kTag, "diff %s %s ranges:%s", when, rg.name, line.c_str());
            line.clear();
        }
    }
    if (!line.empty()) NXLOG_I(kTag, "diff %s %s ranges:%s", when, rg.name, line.c_str());
    std::memcpy(rg.copy.data(), now_b, rg.len);
    return total;
}

void diff_all(const char* when) {
    const uint64_t r = root();
    if (!r) return;
    for (Region& rg : g_reg) diff_log(rg, r, when);
}
void diff_reset() {
    const uint64_t r = root();
    if (!r) return;
    for (Region& rg : g_reg) diff_take(rg, r);
}

// ---- growth (A) ----
bool g_skip_all = false;   // NXRT_WS_BATCH_SKIPALL=1: all three skipped for the whole run (the daily reset test)
int on_grow(::Ctx*, uint64_t addr, void*) {
    if (!g_skip_all && g_skip.load(std::memory_order_relaxed) != addr) return 0;
    g_skipped.fetch_add(1, std::memory_order_relaxed);
    return 1;
}

// ---- action starts ----
std::mutex g_amu;
std::map<std::string, uint64_t> g_act_tally;   // "id <- caller1 <- caller2" -> count (this phase)
std::atomic<uint64_t> g_act_logged{0}, g_act_all{0};

std::string hexs(uint64_t v) { char t[24]; std::snprintf(t, sizeof t, "0x%llx", static_cast<unsigned long long>(v)); return t; }

int on_action(::Ctx* c, uint64_t, void*) {
    const uint64_t comp = c->x[19];
    const uint32_t id = static_cast<uint32_t>(c->x[28]);
    const uint64_t m = wp::manager(g_base);
    if (!m) return 0;
    uint64_t actor = 0;
    for (uint64_t i = 0; i < L::kManagerKind2Count && !actor; ++i) {
        const uint64_t a = guest::deref(m + L::kManagerKind2 + 8 * i);
        if (!guest::ok(a, 0x3d20)) continue;
        if (guest::rd<uint64_t>(a + kActionObj) == comp || (comp >= a && comp < a + 0x3d20)) actor = a;
    }
    if (!actor) return 0;   // a player or another kind
    uint64_t l1 = 0, l2 = 0, l3 = 0;
    const uint64_t fp = c->x[29];
    if (guest::ok(fp, 16)) {
        l1 = guest::rd<uint64_t>(fp + 8);
        const uint64_t fp2 = guest::rd<uint64_t>(fp);
        if (guest::ok(fp2, 16)) {
            l2 = guest::rd<uint64_t>(fp2 + 8);
            const uint64_t fp3 = guest::rd<uint64_t>(fp2);
            if (guest::ok(fp3, 16)) l3 = guest::rd<uint64_t>(fp3 + 8);
        }
    }
    auto rel = [](uint64_t v) { return v >= g_base && v < g_base + 0x4000000 ? v - g_base : v; };
    const uint32_t chara = guest::rd<uint32_t>(actor + L::kResidentChara);
    g_act_all.fetch_add(1, std::memory_order_relaxed);
    const std::string key = std::to_string(id) + " <- " + hexs(rel(l1)) + " <- " + hexs(rel(l2)) + " <- " + hexs(rel(l3));
    {
        std::lock_guard<std::mutex> lk(g_amu);
        ++g_act_tally[key];
    }
    if (g_act_logged.fetch_add(1) < 150)
        NXLOG_I(kTag, "action start: resident chara %u actor 0x%04x id %u, callers %s, logic off %d", chara, guest::rd<uint16_t>(actor + L::kPlayerActorId),
                id, key.c_str(), 1);
    return 0;
}

void action_report(const char* when) {
    std::map<std::string, uint64_t> t;
    {
        std::lock_guard<std::mutex> lk(g_amu);
        t.swap(g_act_tally);
    }
    uint64_t n = 0;
    for (const auto& [k, v] : t) n += v;
    NXLOG_I(kTag, "actions %s: %llu resident action starts", when, static_cast<unsigned long long>(n));
    for (const auto& [k, v] : t) NXLOG_I(kTag, "actions %s:   %llu x %s", when, static_cast<unsigned long long>(v), k.c_str());
}

// ---- areas (C) and leave ----
int on_load_job(::Ctx* c, uint64_t, void*) {
    const uint64_t g = gm();
    NXLOG_I(kTag, "load job 0x5a8748(x0 0x%llx, x1 0x%llx, x2 0x%llx, x3 0x%llx): GM+0x18 stage %u, +0x20 %u (CMNDAT), +0x24 %u (STGDAT), request +0x48 %u",
            static_cast<unsigned long long>(c->x[0]), static_cast<unsigned long long>(c->x[1]), static_cast<unsigned long long>(c->x[2]),
            static_cast<unsigned long long>(c->x[3]), g ? guest::rd<uint8_t>(g + 0x18) : 0xffu, g ? guest::rd<uint32_t>(g + 0x20) : 0xffu,
            g ? guest::rd<uint32_t>(g + 0x24) : 0xffu, g ? guest::rd<uint8_t>(g + 0x48) : 0xffu);
    return 0;
}

int on_trip_act(::Ctx* c, uint64_t, void*) {
    const uint64_t rec = c->x[0];
    NXLOG_I(kTag, "trip act 0xbcde0: rec phase %d kind %u stage %u arg %u", guest::ok(rec, 0x20) ? guest::rd<int32_t>(rec) : -9,
            guest::ok(rec, 0x20) ? guest::rd<uint32_t>(rec + 4) : 0, guest::ok(rec, 0x20) ? guest::rd<uint8_t>(rec + 8) : 0,
            guest::ok(rec, 0x20) ? guest::rd<uint8_t>(rec + 9) : 0);
    return 0;
}

std::string bits(uint64_t r) {
    std::string s;
    for (int st = 1; st < 0x20; ++st)
        if (guest::rd<uint8_t>(r + kVisited + (st >> 3)) & (1 << (st & 7))) s += " " + hexs(static_cast<uint64_t>(st));
    return s;
}

struct State {
    bool up = false, ever_up = false;
    double u0 = 0, next_diff = 0;
    int phase = -1;
    double phase_s = 0;
    uint32_t mask0 = 0;
    // areas
    int a_step = 0;
    double a_t = 0;
    int a_stage = -1, a_ups = 0;
    // leave
    int l_step = 0;
    double l_t = 0, on_t = 0;
    // churn
    int c_step = 0;
    double c_t = 0;
    uint32_t c_chara = 0;
    std::vector<uint8_t> c_rec;
} g;

struct MaskPhase {
    const char* name;
    int bit;
    bool set;
};
const MaskPhase kMaskPhases[] = {{"base", -1, false}, {"clr0", 0, false},  {"clr16", 16, false}, {"clr6", 6, false},   {"clr19", 19, false},
                                 {"clr4", 4, false},  {"clr18", 18, false}, {"clr20", 20, false}, {"clr26", 26, false}, {"clr27", 27, false},
                                 {"clr28", 28, false}, {"clr5", 5, false},  {"set31", 31, true},  {"base2", -1, false}};
struct GrowPhase {
    const char* name;
    uint64_t skip;
};
const GrowPhase kGrowPhases[] = {{"base", 0}, {"skip1ef1c0", kGrowB}, {"skip1e5c48", kGrowA}, {"skip1f7ce0", kGrowC}, {"base2", 0}};

void growth_step(double since) {
    constexpr size_t n = sizeof kGrowPhases / sizeof kGrowPhases[0];
    const double start = 30.0;
    if (since < start) return;
    const int ph = static_cast<int>((since - start) / g_phase_s);
    const uint64_t r = root();
    if (ph != g.phase) {
        if (g.phase >= 0) {
            const std::string w = std::string("end ") + kGrowPhases[g.phase].name;
            diff_all(w.c_str());
            shot(std::string("grow_") + kGrowPhases[g.phase].name);
            NXLOG_I(kTag, "growth phase %s ended: %llu skipped calls; daytime %.1f", kGrowPhases[g.phase].name,
                    static_cast<unsigned long long>(g_skipped.exchange(0)), r ? guest::rd<float>(r + L::kDaytime) : -1.f);
        }
        g.phase = ph;
        if (ph >= static_cast<int>(n)) {
            g_skip = 0;
            NXLOG_I(kTag, "growth: done; quitting");
            play::request_quit("ws batch probe: growth done");
            m_growth = false;
            return;
        }
        diff_reset();
        g_skip = kGrowPhases[ph].skip ? g_base + kGrowPhases[ph].skip : 0;
        g.next_diff = since + 10;
        NXLOG_I(kTag, "growth phase %s starts (skip %s) at U%+.0f; daytime %.1f", kGrowPhases[ph].name, hexs(kGrowPhases[ph].skip).c_str(), since,
                r ? guest::rd<float>(r + L::kDaytime) : -1.f);
        return;
    }
    if (since >= g.next_diff) {
        g.next_diff = since + 10;
        if (r) diff_log(g_reg[2], r, kGrowPhases[ph].name);   // the growth block every 10 s; the whole tree at the phase end
    }
}

void mask_step(double t) {
    constexpr size_t n = sizeof kMaskPhases / sizeof kMaskPhases[0];
    if (g.on_t == 0) g.on_t = t;
    const double since = t - g.on_t - 10.0;
    if (since < 0) return;
    const uint64_t gg = gm();
    if (!gg) return;
    const int ph = static_cast<int>(since / g_phase_s);
    if (ph != g.phase) {
        if (g.phase >= 0) {
            const std::string w = std::string("end ") + kMaskPhases[g.phase].name;
            diff_all(w.c_str());
            action_report(w.c_str());
            shot(std::string("mask_") + kMaskPhases[g.phase].name);
            guest::wr<uint32_t>(gg + kMask, g.mask0);
        }
        g.phase = ph;
        if (ph >= static_cast<int>(n)) {
            NXLOG_I(kTag, "mask: done (mask back to 0x%08x)", g.mask0);
            m_mask = false;
            return;
        }
        g.mask0 = guest::rd<uint32_t>(gg + kMask);
        diff_reset();
        NXLOG_I(kTag, "mask phase %s starts: GM+0x8c = 0x%08x, GM+0x90 = 0x%02x", kMaskPhases[ph].name, g.mask0, guest::rd<uint8_t>(gg + 0xb0ull));
    }
    const MaskPhase& p = kMaskPhases[ph];
    if (p.bit < 0) return;
    const uint32_t m = guest::rd<uint32_t>(gg + kMask);
    const uint32_t want = p.set ? (m | (1u << p.bit)) : (m & ~(1u << p.bit));
    if (want != m) guest::wr<uint32_t>(gg + kMask, want);
}

void file_trip(::Ctx* c, int stage) {
    const uint64_t gg = gm();
    if (!gg) return;
    const uint64_t rec = gg + L::kTripRecord;
    NXLOG_I(kTag, "areas: filing 0xbd5a0(rec, 0x%x, 0, 1, 0, 0); rec phase before %d", stage, guest::rd<int32_t>(rec));
    guest::call_n<8>(c, g_base + kTripFile, {rec, static_cast<uint64_t>(stage), 0, 1, 0, 0, 0, 0});
    NXLOG_I(kTag, "areas: filed; rec phase %d kind %u stage %u", guest::rd<int32_t>(rec), guest::rd<uint32_t>(rec + 4), guest::rd<uint8_t>(rec + 8));
}

void areas_step(::Ctx* c, double t, bool up) {
    const uint64_t r = root(), gg = gm();
    if (!r || !gg) return;
    switch (g.a_step) {
    case 0:
        if (t - g.u0 < 20) return;
        {
            const uint8_t cur = guest::rd<uint8_t>(gg + 0x30ull), home = guest::rd<uint8_t>(r + kHome);
            NXLOG_I(kTag, "areas: stage %u (GM+0x18), home %u (R+0xa4), visited bits R+0x98 = %02x %02x %02x %02x:%s", cur, home,
                    guest::rd<uint8_t>(r + kVisited), guest::rd<uint8_t>(r + kVisited + 1), guest::rd<uint8_t>(r + kVisited + 2),
                    guest::rd<uint8_t>(r + kVisited + 3), bits(r).c_str());
            const char* e = std::getenv("NXRT_WS_BATCH_STAGE");
            int target = e && *e ? static_cast<int>(std::strtol(e, nullptr, 16)) : -1;
            for (int s = 1; target < 0 && s < 0x20; ++s)
                if (s != cur && s != 0xb && s != 0x11 && !(guest::rd<uint8_t>(r + kVisited + (s >> 3)) & (1 << (s & 7)))) target = s;
            if (target < 0) {
                NXLOG_I(kTag, "areas: no unvisited stage; done");
                g.a_step = 9;
                return;
            }
            const bool visited = guest::rd<uint8_t>(r + kVisited + (target >> 3)) & (1 << (target & 7));
            NXLOG_I(kTag, "areas: target stage 0x%x (visited bit %d)", target, visited ? 1 : 0);
            if (env_on("NXRT_WS_BATCH_PRESET") && !visited) {
                guest::wr<uint8_t>(r + kVisited + (target >> 3), guest::rd<uint8_t>(r + kVisited + (target >> 3)) | (1 << (target & 7)));
                NXLOG_I(kTag, "areas: visited bit of 0x%x PRE-SET (R11-A)", target);
            }
            g.a_stage = target;
            g.a_ups = 0;
            shot("area_before");
            file_trip(c, target);
            g.a_step = 1;
            g.a_t = t;
        }
        return;
    case 1:   // wait for the stage to go down and up again
    case 3:
        if (!up) {
            if (g.a_ups == 0) { g.a_ups = 1; NXLOG_I(kTag, "areas: stage down %.1f s after the filing", t - g.a_t); }
            return;
        }
        if (g.a_ups == 1) {
            g.a_ups = 2;
            g.a_t = t;
            NXLOG_I(kTag, "areas: stage up again: GM+0x18 stage %u, +0x24 %u; bits:%s", guest::rd<uint8_t>(gg + 0x30ull), guest::rd<uint32_t>(gg + 0x3cull), bits(r).c_str());
        }
        if (g.a_ups == 2 && t - g.a_t > 25) {
            shot(g.a_step == 1 ? "area_arrived" : "area_home");
            NXLOG_I(kTag, "areas: 25 s after arrival: stage %u, m_stageId R+0x%llx = %u, bits:%s", guest::rd<uint8_t>(gg + 0x30ull),
                    static_cast<unsigned long long>(kStageOff + 0xca1448ull),
                    guest::rd<uint8_t>(r + kStageOff + 0xca1448ull), bits(r).c_str());
            if (g.a_step == 1 && env_on("NXRT_WS_BATCH_RETURN")) {
                g.a_ups = 0;
                g.a_t = t;
                file_trip(c, guest::rd<uint8_t>(r + kHome));
                g.a_step = 3;
            } else {
                g.a_step = 9;
                NXLOG_I(kTag, "areas: done; quitting");
                play::request_quit("ws batch probe: areas done");
            }
        } else if (g.a_ups == 0 && t - g.a_t > 90) {
            NXLOG_W(kTag, "areas: the stage never went down 90 s after the filing (rec phase %d); done", guest::rd<int32_t>(gg + L::kTripRecord));
            g.a_step = 9;
            play::request_quit("ws batch probe: areas timeout");
        }
        return;
    default:
        return;
    }
}

void leave_step(::Ctx* c, double t, bool up) {
    if (g.l_step == 0) {
        if (g.on_t == 0) g.on_t = t;
        if (t - g.on_t < 20) return;
        const uint64_t gg = gm(), tm = guest::deref(g_base + kTripMgr);
        if (!gg || !guest::ok(tm, 0x40)) return;
        shot("leave_before");
        guest::wr<uint32_t>(gg + kQuitReq, 2);
        guest::wr<uint16_t>(gg + kQuitReq + 4, 0);
        guest::wr<uint8_t>(gg + kQuitReq + 6, 0);
        guest::wr<uint64_t>(gg + kQuitReq + 8, 0x1ffffffffull);
        guest::wr<uint16_t>(gg + kQuitReq + 0x10, 0xffff);
        NXLOG_I(kTag, "leave: quit request written (GM+0x78 = 2, +0x80 = 0x1ffffffff, +0x88 = 0xffff); trip request GM+0x48 stage %u; submitting 0x113b460(TM, 4)",
                guest::rd<uint8_t>(gg + 0x48));
        guest::call(c, g_base + kSubmitScene, tm, 4);
        NXLOG_I(kTag, "leave: submitted");
        g.l_step = 1;
        g.l_t = t;
        return;
    }
    if (g.l_step == 1 && !up) {
        NXLOG_I(kTag, "leave: stage down %.1f s after the submit", t - g.l_t);
        g.l_step = 2;
    } else if (g.l_step == 2 && up) {
        NXLOG_I(kTag, "leave: a stage is up again %.1f s after the submit (the title was passed again)", t - g.l_t);
        g.l_step = 3;
        g.l_t = t;
    } else if (g.l_step == 3 && t - g.l_t > 20) {
        shot("leave_after_up");
        g.l_step = 4;
    }
    static double last = 0;
    if (g.l_step >= 1 && g.l_step < 4 && t - last > 5) {
        last = t;
        if (g.l_step == 2) shot("leave_t" + std::to_string(static_cast<int>(t - g.l_t)));
        NXLOG_I(kTag, "leave: step %d, %.0f s after the submit, stage up %d", g.l_step, t - g.l_t, up ? 1 : 0);
    }
}

uint64_t pick_resident() {
    const uint64_t m = wp::manager(g_base);
    uint64_t pl = wp::in_slot(g_base, 1);
    if (!pl) pl = wp::in_slot(g_base, 0);
    float p[4] = {};
    if (!m || !pl || !wp::position(pl, p)) return 0;
    uint64_t best = 0;
    float bd = 1e30f;
    for (uint64_t i = 0; i < L::kManagerKind2Count; ++i) {
        const uint64_t a = guest::deref(m + L::kManagerKind2 + 8 * i);
        if (!guest::ok(a, 0x3d20) || guest::rd<uint32_t>(a + L::kResidentChara) >= L::kCharaCount) continue;
        const float dx = guest::rd<float>(a + L::kPosition) - p[0], dz = guest::rd<float>(a + L::kPosition + 8) - p[2];
        if (dx * dx + dz * dz < bd) { bd = dx * dx + dz * dz; best = a; }
    }
    return best;
}

void churn_step(::Ctx* c, double since) {
    static const double kAt = [] { const char* e = std::getenv("NXRT_WS_BATCH_CHURN_S"); return e && *e ? std::atof(e) : 120.0; }();
    const double at[2] = {kAt, kAt + 45};
    if (g.c_step >= 4) return;
    const int round = g.c_step / 2;
    if (g.c_step % 2 == 0) {
        if (since < at[round]) return;
        const uint64_t a = pick_resident();
        if (!a) return;
        g.c_chara = guest::rd<uint32_t>(a + L::kResidentChara);
        g.c_rec = wr::record(g_base, g.c_chara);
        std::string why;
        const uint16_t id = guest::rd<uint16_t>(a + L::kPlayerActorId);
        const bool ok = wr::remove(c, g_base, a, &why);
        NXLOG_I(kTag, "churn %d: resident chara %u (actor 0x%04x) removed: %s%s; alive after: %d", round + 1, g.c_chara, id, ok ? "yes" : "NO ", why.c_str(),
                wr::actor_of(g_base, g.c_chara) ? 1 : 0);
        g.c_t = since;
        ++g.c_step;
    } else if (since - g.c_t >= 8) {
        std::string why;
        if (const uint64_t now_a = wr::actor_of(g_base, g.c_chara)) {
            NXLOG_I(kTag, "churn %d: chara %u came back by itself (actor 0x%04x): no spawn", round + 1, g.c_chara, guest::rd<uint16_t>(now_a + L::kPlayerActorId));
        } else {
            const uint64_t a = wr::spawn(c, g_base, g.c_chara, g.c_rec, &why);
            NXLOG_I(kTag, "churn %d: chara %u spawned again: %s%s", round + 1, g.c_chara, a ? hexs(guest::rd<uint16_t>(a + L::kPlayerActorId)).c_str() : "NO ",
                    why.c_str());
        }
        ++g.c_step;
    }
}

void game_frame(::Ctx* c) {
    if (!g_on || !g_base) return;
    const double t = now();
    const bool up = wp::world_up(g_base);
    if (up != g.up) {
        g.up = up;
        NXLOG_I(kTag, "stage %s", up ? "up" : "down");
        if (up && !g.ever_up) {
            g.ever_up = true;
            g.u0 = t;
        }
    }
    if (!g.ever_up) return;
    if (m_growth && up) growth_step(t - g.u0);
    if (m_mask && up) mask_step(t);
    if (m_areas) areas_step(c, t, up);
    if (m_leave) leave_step(c, t, up);
    if (m_churn && up) churn_step(c, t - g.u0);
}

void install(const FeatureInstall& in) {
    const char* v = std::getenv("NXRT_WS_BATCH");
    g_on = v && *v && *v != '0';
    if (!g_on) return;
    const std::string modes = v;
    auto has = [&](const char* m) { return modes.find(m) != std::string::npos; };
    m_growth = has("growth");
    m_mask = has("mask");
    m_actions = has("actions") || m_mask;
    m_areas = has("areas");
    m_leave = has("leave");
    m_churn = has("churn");
    g_base = in.base;
    const char* ph = std::getenv("NXRT_WS_BATCH_PHASE");
    g_phase_s = ph && *ph ? std::atof(ph) : (m_growth ? 90.0 : 25.0);
    g = State{};
    g_skip_all = env_on("NXRT_WS_BATCH_SKIPALL");
    if (m_growth) {
        in.hooks.add_entry(in.base + kGrowA, &on_grow);
        in.hooks.add_entry(in.base + kGrowB, &on_grow);
        in.hooks.add_entry(in.base + kGrowC, &on_grow);
    }
    if (m_actions) in.hooks.add_mid(in.base + kActionRecord, &on_action);
    if (m_areas || m_leave) {
        in.hooks.add_entry(in.base + kLoadJob, &on_load_job);
        in.hooks.add_entry(in.base + kTripActFn, &on_trip_act);
    }
    NXLOG_I(kTag, "batch probe on: '%s' (growth %d mask %d actions %d areas %d leave %d churn %d), phase %.0f s, skip all %d", v, m_growth, m_mask, m_actions,
            m_areas, m_leave, m_churn, g_phase_s, g_skip_all);
}

void remove() {
    if (g_on && m_actions) action_report("at stop");
    g_on = false;
    g_skip = 0;
}

}  // namespace

const Feature kWsBatchProbeFeature = {.name = "ws_batch_probe", .install = &install, .remove = &remove, .game_frame = &game_frame};

}  // namespace nxrt::games::pkp
