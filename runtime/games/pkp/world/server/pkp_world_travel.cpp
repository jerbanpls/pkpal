// SPDX-License-Identifier: GPL-3.0-or-later
// World server: the area move on the server's own game (pkp_world_travel.h).
#include "world/server/pkp_world_travel.h"

#include <chrono>
#include <cstdio>
#include <cstring>
#include <mutex>

#include "core/pkp_guest.h"
#include "core/pkp_hook_set.h"
#include "core/pkp_layout.h"
#include "core/pkp_save_files.h"
#include "nxrt/log.h"
#include "world/shared/pkp_world_players.h"

namespace nxrt::games::pkp::world::server::travel {
namespace {

using proto::kTag;
namespace L = layout;

enum class Phase : uint8_t { Idle, Waiting, Moving, Settling };

uint64_t g_base = 0;
std::mutex g_mu;
// shared (g_mu)
std::vector<Request> g_requests;
bool g_begin_new = false, g_busy = false;
uint32_t g_begin_id = 0;
trip::Move g_begin_move;
bool g_begin_map = false;
proto::TravelReason g_begin_reason = proto::TravelReason::Map;
uint8_t g_begin_requester = proto::kTravelByServer;
dream::State g_begin_dream;
bool g_have_result = false;
Result g_result;
// game thread
Phase g_phase = Phase::Idle;
uint32_t g_id = 0;
trip::Move g_move;
proto::TravelReason g_reason = proto::TravelReason::Map;
uint8_t g_requester = proto::kTravelByServer;
dream::State g_dream;
bool g_dream_disk_checked = false;
bool g_saw_down = false;
double g_since = 0, g_filed_s = 0, g_up_s = 0;
std::string g_wait_why;   // the last "waits to file" reason logged (a line per change)
uint64_t g_story_seen = 0, g_refused = 0;
trip::Move g_last_story;
double g_last_story_s = -1e9;

double now_s() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

void report(bool ok, const std::string& why, ::Ctx* c) {
    Result r;
    r.id = g_id;
    r.ok = ok;
    r.why = why;
    r.stage = trip::stage(g_base);
    r.move_s = g_filed_s ? now_s() - g_filed_s : 0;
    if (const uint64_t own = players::in_slot(g_base, 0)) {
        float p[4] = {};
        players::position(own, p);
        std::memcpy(r.at, p, sizeof r.at);
        r.heading = guest::rd<float>(own + L::kHeading);
    }
    (void)c;
    if (ok)
        NXLOG_I(kTag, "server travel %u: arrived in stage %d after %.1f s: the server's own player stands at %.1f %.1f %.1f heading %.2f", g_id,
                r.stage, r.move_s, r.at[0], r.at[1], r.at[2], r.heading);
    else
        NXLOG_W(kTag, "server travel %u: FAILED in stage %d: %s", g_id, r.stage, why.c_str());
    std::lock_guard<std::mutex> lk(g_mu);
    g_result = r;
    g_have_result = true;
    g_busy = false;
    g_phase = Phase::Idle;
}

bool same(const trip::Move& a, const trip::Move& b) {
    return a.filer == b.filer && a.stage == b.stage && a.index == b.index && std::memcmp(a.w, b.w, sizeof a.w) == 0;
}

// Both filers' entries: our replay passes, everything else is refused (and a story move becomes a request).
int on_filer(::Ctx* c, uint64_t addr, void*) {
    if (!g_base || trip::replaying()) return 0;
    const bool by_index = addr == g_base + L::kMoveByIndex;
    const uint64_t lr = c->x[30];
    trip::Move m;
    m.filer = by_index ? trip::Filer::ByIndex : trip::Filer::ByStage;
    if (by_index) {
        m.index = static_cast<uint32_t>(c->x[1]);
        m.w[0] = static_cast<uint32_t>(c->x[2]);
        m.stage = trip::index_stage(c, g_base, m.index);
    } else {
        m.stage = static_cast<uint8_t>(c->x[1]);
        for (int i = 0; i < 4; ++i) m.w[i] = static_cast<uint32_t>(c->x[2 + i]);
    }
    c->x[0] = 0;
    const double t = now_s();
    if (trip::dream_island_caller(g_base, lr)) {
        // #1270: offline 0x99ae98 files stage 0xc with w4 = 1 (m.w[2] == 1).
        if (g_phase == Phase::Moving && g_reason == proto::TravelReason::DreamEnter &&
            (m.stage == L::kStageDreamOffline || m.stage == L::kStageDreamIsland)) {
            NXLOG_I(kTag, "server travel %u: allowing Dream Island state machine filing %s from main+0x%llx", g_id, trip::describe(m).c_str(),
                    static_cast<unsigned long long>(lr - g_base));
            return 0;
        }
        if (++g_refused <= 20 || g_refused % 100 == 0)
            NXLOG_I(kTag, "server travel: the server's game filed %s from main+0x%llx: REFUSED, unexpected Dream Island filing (phase %u, refusal %llu)",
                    trip::describe(m).c_str(), static_cast<unsigned long long>(lr - g_base), static_cast<unsigned>(g_phase),
                    static_cast<unsigned long long>(g_refused));
        return 1;
    }
    if (m.stage == L::kStageCloudIsland) {
        if (++g_refused <= 20 || g_refused % 100 == 0)
            NXLOG_I(kTag, "server travel: the server's game filed %s from main+0x%llx: REFUSED, Cloud Island is not reachable in world mode (refusal %llu)",
                    trip::describe(m).c_str(), static_cast<unsigned long long>(lr - g_base), static_cast<unsigned long long>(g_refused));
        return 1;
    }
    ++g_story_seen;
    if (same(m, g_last_story) && t - g_last_story_s < kAskAgainSeconds) return 1;
    g_last_story = m;
    g_last_story_s = t;
    char why[96];
    std::snprintf(why, sizeof why, "the server's game filed it from main+0x%llx", static_cast<unsigned long long>(lr - g_base));
    NXLOG_I(kTag, "server travel: %s %s (stage %d, record phase 0x%x): held, it goes to the players' vote (story filing %llu)", why,
            trip::describe(m).c_str(), trip::stage(g_base), trip::phase(g_base), static_cast<unsigned long long>(g_story_seen));
    std::lock_guard<std::mutex> lk(g_mu);
    g_requests.push_back({m, proto::TravelReason::Story, {}, why});
    return 1;
}

// H8: Drifloon talk on the server called kDreamIslandEnter (0x9a50ac). Cut it and route through the O1 vote.
int on_dream_enter(::Ctx* c, uint64_t, void*) {
    if (!g_base || dream::replaying()) return 0;
    dream::State ds;
    ds.seed = static_cast<uint32_t>(c->x[2]);
    ds.theme = static_cast<uint16_t>(c->x[3]);
    ds.themed = static_cast<uint8_t>(c->x[4] & 1);
    ds.param = static_cast<uint16_t>(c->x[5]);
    ds.scale = c->v[0].f[0] > 0.0f ? c->v[0].f[0] : 1.0f;
    const int here = trip::stage(g_base);
    ds.return_stage = (here >= 1 && here <= trip::kMaxStage && here != L::kStageDreamIsland && here != L::kStageCloudIsland)
                          ? static_cast<uint8_t>(here)
                          : 1;
    trip::Move m;
    m.stage = L::kStageDreamOffline;
    m.w[2] = 1;
    const double t = now_s();
    if (same(m, g_last_story) && t - g_last_story_s < kAskAgainSeconds) return 1;
    g_last_story = m;
    g_last_story_s = t;
    NXLOG_I(kTag, "server dream: kDreamIslandEnter cut from main+0x%llx (%s): routed to O1 travel vote",
            static_cast<unsigned long long>(c->x[30] - g_base), dream::describe(ds).c_str());
    std::lock_guard<std::mutex> lk(g_mu);
    g_requests.push_back({m, proto::TravelReason::DreamEnter, ds, "Dream Island trip"});
    return 1;
}

// H8: Drifloon talk on Dream Island called kDreamIslandLeave (0x9a5260). Cut it and route through the O1 vote.
int on_dream_leave(::Ctx* c, uint64_t, void*) {
    if (!g_base || dream::replaying()) return 0;
    const uint8_t ret = dream::read_return_stage(g_base);
    trip::Move m;
    m.stage = ret;
    m.w[2] = 1;
    dream::State ds;
    dream::read_memory(g_base, &ds);
    ds.return_stage = ret;
    const double t = now_s();
    if (same(m, g_last_story) && t - g_last_story_s < kAskAgainSeconds) return 1;
    g_last_story = m;
    g_last_story_s = t;
    NXLOG_I(kTag, "server dream: kDreamIslandLeave cut from main+0x%llx (return stage %u): routed to O1 travel vote",
            static_cast<unsigned long long>(c->x[30] - g_base), ret);
    std::lock_guard<std::mutex> lk(g_mu);
    g_requests.push_back({m, proto::TravelReason::DreamLeave, ds, "leave Dream Island"});
    return 1;
}

// H8: kSaveRequest (0x241324) refuses kind 0/1 when stage_table[stage]+3 == 0 (Dream Island stage 0xb).
// Rewriting kind -> 2 passes 0x241324's gate AND lets 0x5a7c20 write CMNDAT + STGDAT11 + SCSHDAT (only kind 3 skips STGDAT).
int on_save_request(::Ctx* c, uint64_t, void*) {
    if (!g_base || trip::stage(g_base) != L::kStageDreamIsland) return 0;
    const uint64_t req = c->x[1];
    if (!guest::ok(req, 12)) return 0;
    const uint8_t req_stage = guest::rd<uint8_t>(req + 4);
    const uint32_t req_kind = guest::rd<uint32_t>(req + 8);
    if (req_stage == L::kStageDreamIsland && req_kind != 2) {
        guest::wr<uint32_t>(req + 8, 2);
        NXLOG_I(kTag, "server dream: kSaveRequest for stage 0xb: rewrote kind %u -> 2 so STGDAT11.BIN is written", req_kind);
    }
    return 0;
}

}  // namespace

void install(HookSet& hooks, uint64_t base) {
    g_base = base;
    g_phase = Phase::Idle;
    g_dream_disk_checked = false;
    hooks.add_entry(base + L::kMoveByStage, &on_filer);
    hooks.add_entry(base + L::kMoveByIndex, &on_filer);
    hooks.add_entry(base + L::kDreamIslandEnter, &on_dream_enter);
    hooks.add_entry(base + L::kDreamIslandLeave, &on_dream_leave);
    hooks.add_entry(base + L::kSaveRequest, &on_save_request);
    trip::install(hooks, base, "server");
}

void stop() {
    g_base = 0;
    trip::reset();
    std::lock_guard<std::mutex> lk(g_mu);
    g_requests.clear();
    g_begin_new = g_busy = g_have_result = false;
}

std::vector<Request> take_requests() {
    std::lock_guard<std::mutex> lk(g_mu);
    std::vector<Request> v;
    v.swap(g_requests);
    return v;
}

void begin(uint32_t id, const trip::Move& m, bool map, proto::TravelReason reason, uint8_t requester, const dream::State& dream_state) {
    std::lock_guard<std::mutex> lk(g_mu);
    g_begin_new = true;
    g_busy = true;
    g_begin_id = id;
    g_begin_move = m;
    g_begin_map = map;
    g_begin_reason = reason;
    g_begin_requester = requester;
    g_begin_dream = dream_state;
    NXLOG_I(kTag, "server travel %u: begins (%s): %s%s%s", id, proto::reason_name(reason), trip::describe(m).c_str(),
            map ? " (a map departure: w2 from the game on filing)" : "",
            reason == proto::TravelReason::DreamEnter ? (" [" + dream::describe(dream_state) + "]").c_str() : "");
}

bool busy() {
    std::lock_guard<std::mutex> lk(g_mu);
    return g_busy;
}

bool take_result(Result* out) {
    std::lock_guard<std::mutex> lk(g_mu);
    if (!g_have_result) return false;
    *out = g_result;
    g_have_result = false;
    return true;
}

void game_frame(::Ctx* c, bool up) {
    if (!g_base) return;
    // #1270: on server restart mid-Dream-Island, restore memory-only Dream Island state from world-server/dream-state.bin once stage 0xc/0xb is up.
    if (up && !g_dream_disk_checked) {
        g_dream_disk_checked = true;
        const int stg = trip::stage(g_base);
        if (stg == L::kStageDreamOffline || stg == L::kStageDreamIsland) {
            dream::State ds;
            if (dream::load_disk(save_files::u8(save_files::save_dir()), &ds)) dream::apply_memory(g_base, ds, "server boot");
        }
    }
    const double t = now_s();
    bool map = false;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        if (g_begin_new) {
            g_begin_new = false;
            g_id = g_begin_id;
            g_move = g_begin_move;
            map = g_begin_map;
            g_reason = g_begin_reason;
            g_requester = g_begin_requester;
            g_dream = g_begin_dream;
            g_phase = Phase::Waiting;
            g_since = t;
            g_filed_s = 0;
            g_saw_down = false;
            g_wait_why.clear();
        }
    }
    switch (g_phase) {
        case Phase::Idle: return;
        case Phase::Waiting: {
            std::string busy;
            if (!up || !trip::idle(g_base, &busy)) {
                if (busy != g_wait_why) {
                    NXLOG_I(kTag, "server travel %u: waits to file (%.2f s in): %s", g_id, t - g_since, up ? busy.c_str() : "the stage is not up");
                    g_wait_why = busy;
                }
                if (t - g_since > kFileWaitSeconds)
                    report(false, "the stage was not ready for a move within " + std::to_string(static_cast<int>(kFileWaitSeconds)) +
                                      " s (stage up " + std::to_string(up ? 1 : 0) + ": " + busy + ")",
                           c);
                return;
            }
            g_wait_why.clear();
            std::string why;
            if (g_reason == proto::TravelReason::DreamEnter) {
                // #1270: queue seed/theme/themed + islandState+0x1dc=1; trip.cpp applies it at loader step entry on state 11 (teardown
                // zeroes islandState before then, and state 11's 0xb2748 reads it).
                dream::apply_memory(g_base, g_dream, "server enter");
                dream::set_pending_enter(g_dream);
                dream::save_disk(save_files::u8(save_files::save_dir()), g_dream);
                NXLOG_I(kTag, "server travel %u: Dream Island state set %.2f s after it began (requester %u; %s); filing stage 0xc (w4=1)", g_id,
                        t - g_since, static_cast<unsigned>(g_requester), dream::describe(g_dream).c_str());
            } else if (g_reason == proto::TravelReason::DreamLeave || dream::active(g_base)) {
                dream::clear_pending_enter();
                dream::clear_phases(g_base);
                dream::remove_disk(save_files::u8(save_files::save_dir()));
            }
            if (map && g_move.filer == trip::Filer::ByStage) g_move.w[0] = trip::map_flag(c, g_base, g_move.stage);
            if (!trip::file(c, g_base, g_move, &why)) return report(false, "the filer did not take it: " + why, c);
            g_filed_s = t;
            g_phase = Phase::Moving;
            NXLOG_I(kTag, "server travel %u: filed %s %.2f s after it began; the server's game leaves stage %d", g_id, trip::describe(g_move).c_str(),
                    t - g_since, trip::stage(g_base));
            return;
        }
        case Phase::Moving:
            if (!up && !g_saw_down) {
                g_saw_down = true;
                NXLOG_I(kTag, "server travel %u: the stage went down %.1f s after the filing", g_id, t - g_filed_s);
            }
            if (g_saw_down && up) {
                g_phase = Phase::Settling;
                g_up_s = t;
                NXLOG_I(kTag, "server travel %u: stage %d is up %.1f s after the filing (target %u)", g_id, trip::stage(g_base), t - g_filed_s,
                        g_move.stage);
            } else if (t - g_filed_s > kMoveSeconds) {
                report(false, "no new stage came up within " + std::to_string(static_cast<int>(kMoveSeconds)) + " s of the filing (stage down " +
                                  std::to_string(g_saw_down ? 1 : 0) + ", record phase " + std::to_string(trip::phase(g_base)) + ")",
                       c);
            }
            return;
        case Phase::Settling:
            if (!up) {   // went down again (a second load): wait for it as before
                g_phase = Phase::Moving;
                return;
            }
            if (t - g_up_s >= kSettleSeconds) {
                        report(true, "", c);
            }
            return;
    }
}

}  // namespace nxrt::games::pkp::world::server::travel
