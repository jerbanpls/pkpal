// SPDX-License-Identifier: GPL-3.0-or-later
// World server: the join snapshot and the world save (pkp_world_snapshot.h).
#include "world/server/pkp_world_snapshot.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <map>
#include <mutex>
#include <thread>

#include "core/pkp_guest.h"
#include "core/pkp_layout.h"
#include "nxrt/log.h"
#include "nxrt/services_api.h"
#include "world/server/pkp_world_backups.h"
#include "world/server/pkp_world_regions.h"
#include "world/shared/pkp_world_dream.h"
#include "world/shared/pkp_world_players.h"
#include "world/shared/pkp_world_trip.h"

namespace nxrt::games::pkp::world::server::snapshot {
namespace {

using proto::kTag;
namespace L = layout;
namespace fsapi = nxrt::services::fsapi;

constexpr const char* kCaptureDir = "/G00/";   // the game's save of the world (G0.3-RUNTIME 1): the autosave writes only there
constexpr const char* kSaveKey = "account/";   // the user's save data (fs.cpp save_key)
constexpr double kStartSeconds = 10.0;         // the autosave must leave idle this soon after the ask
constexpr double kRunSeconds = 60.0;           // and be back at idle this soon after that
constexpr int kTries = 3;
constexpr double kFlagsWaitSeconds = 30.0;     // the longest wait for the autosave to be switched on before asking anyway

double now_s() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

// ---- capture (the save writer's thread) ----
std::mutex g_cap_mu;
bool g_capturing = false;
std::map<std::string, std::vector<uint8_t>> g_cap;   // path -> bytes written (by offset)
uint64_t g_cap_writes = 0;

void tap(const std::string& key, const std::string& path, int64_t offset, const void* data, uint64_t n) {
    if (key.rfind(kSaveKey, 0) != 0 || path.rfind(kCaptureDir, 0) != 0 || offset < 0) return;
    std::lock_guard<std::mutex> lk(g_cap_mu);
    if (!g_capturing) {
        NXLOG_I(kTag, "snapshot: %s written outside a capture (%llu bytes at %lld): the game saved on its own", path.c_str(),
                static_cast<unsigned long long>(n), static_cast<long long>(offset));
        return;
    }
    std::vector<uint8_t>& b = g_cap[path];
    const uint64_t end = static_cast<uint64_t>(offset) + n;
    if (end > b.size()) b.resize(static_cast<size_t>(end));
    if (n) std::memcpy(b.data() + offset, data, static_cast<size_t>(n));
    ++g_cap_writes;
    NXLOG_D(kTag, "snapshot: captured %s @%lld +%llu", path.c_str(), static_cast<long long>(offset), static_cast<unsigned long long>(n));
}

// ---- the request (main thread asks, game thread runs) ----
enum class Phase { Idle, Asked, Running };
std::mutex g_mu;
uint64_t g_base = 0;
bool g_wanted = false;              // an ask not yet started
std::string g_why;
std::atomic<Phase> g_phase{Phase::Idle};   // written on the game thread
double g_ask_s = 0, g_phase_s = 0;  // game thread
int g_tries = 0;
uint32_t g_next_id = 1;
uint32_t g_gen = 0;                 // game thread: the asks so far (the current one's number)
bool g_have = false;
Result g_result;
bool g_waited_logged = false;       // also: the wait for the world / autosave started (g_wait_s)
double g_wait_s = 0;

void finish(Result r) {
    std::lock_guard<std::mutex> lk(g_mu);
    g_result = std::move(r);
    g_have = true;
}

void fail(const std::string& why) {
    {
        std::lock_guard<std::mutex> lk(g_cap_mu);
        g_capturing = false;
        g_cap.clear();
    }
    g_phase = Phase::Idle;
    NXLOG_W(kTag, "snapshot: %s (try %d of %d)", why.c_str(), g_tries, kTries);
    if (g_tries < kTries) {
        std::lock_guard<std::mutex> lk(g_mu);
        g_wanted = true;   // try again at the next idle frame
        return;
    }
    g_tries = 0;
    Result r;
    r.why = why;
    finish(std::move(r));
}

// What the autosave's start gate (layout::kAutosaveGate) reads, for the "did not start" line: its answer now, the own player's
// save-block byte, the scene object's state and hold pointer, GM + kStateSaveReady and the world-dirty byte.
std::string gate_state(::Ctx* c, uint64_t gm) {
    const uint64_t scene = guest::rd<uint64_t>(gm + L::kStateSceneObj);
    const bool sc = guest::ok(scene + L::kSceneHold, 8);
    const uint64_t own = players::in_slot(g_base, 0);
    const uint64_t mgr = guest::rd<uint64_t>(g_base + L::kSaveManager), sys = guest::rd<uint64_t>(g_base + L::kSaveSystem);
    const int sys_ready = guest::ok(sys, 8) ? static_cast<int>(guest::call(c, guest::rd<uint64_t>(guest::rd<uint64_t>(sys) + 0x30), sys) & 1) : -1;
    const uint64_t sp = guest::scratch(c);
    auto ask = [&](uint64_t fn) { return static_cast<unsigned>(guest::call(c, g_base + fn, 0, 0, 0, 0, 0, sp) & 1); };
    const uint64_t isl = guest::rd<uint64_t>(guest::rd<uint64_t>(g_base + L::kIslandRoot));
    const uint64_t ps = guest::rd<uint64_t>(g_base + L::kLocalPlayerStates), q = guest::rd<uint64_t>(g_base + L::kEventQueue);
    const int pst = guest::ok(ps + L::kLocalPlayerState, 4) ? static_cast<int>(guest::rd<uint32_t>(ps + L::kLocalPlayerState)) : -1;
    // slot 0's queue records holding a scene (the gate refuses while any does): "scene/event" pairs
    char scenes[96] = "none";
    if (guest::ok(q, L::kQueueRecords * L::kQueueRecSize)) {
        int k = 0;
        for (uint32_t i = 0; i < L::kQueueRecords && k >= 0 && k < static_cast<int>(sizeof scenes) - 16; ++i) {
            const uint64_t rec = q + i * L::kQueueRecSize;
            const uint16_t sc_id = guest::rd<uint16_t>(rec + L::kQueueRecScene);
            if (sc_id < 1 || sc_id > L::kSceneIdMax) continue;
            k += std::snprintf(scenes + k, sizeof scenes - k, "%s%u/%u", k ? " " : "", sc_id, guest::rd<uint16_t>(rec + L::kQueueRecId));
        }
    }
    // the mode stack of slot 0 (*(main + kLocalPlayerStates), 0xa0 bytes per slot): count +0, entries +4.., default +0x90
    char stack[96] = "none";
    if (guest::ok(ps + 0xa0, 4)) {
        const uint32_t n = guest::rd<uint32_t>(ps);
        int k = std::snprintf(stack, sizeof stack, "n %u default %u:", n, guest::rd<uint32_t>(ps + 0x90));
        for (uint32_t i = 0; i < n && i < 8 && k > 0 && k < static_cast<int>(sizeof stack) - 8; ++i)
            k += std::snprintf(stack + k, sizeof stack - k, " %u", guest::rd<uint32_t>(ps + 4 + 4 * i));
    }
    char b[560];
    std::snprintf(b, sizeof b,
                  "gate %u (player 0 state %d [mode stack %s], queued scenes (scene/event) %s, busy %u, island phase %d, mask bit 30 %u, bit 28 %u), save system ready %d, "
                  "save manager state %d, "
                  "own player block byte %d, scene state %u hold 0x%llx, save-ready byte %u, world dirty %u",
                  ask(L::kAutosaveGate), pst, stack, scenes, ask(L::kWorldBusy),
                  guest::ok(isl + L::kIslandPhase, 4) ? static_cast<int>(guest::rd<uint32_t>(isl + L::kIslandPhase)) : -1, ask(L::kMaskBit30),
                  ask(L::kMaskBit28), sys_ready,
                  guest::ok(mgr + L::kSaveManagerState, 4) ? static_cast<int>(guest::rd<uint32_t>(mgr + L::kSaveManagerState)) : -1,
                  own ? guest::rd<uint8_t>(own + L::kPlayerSaveBlock) : -1, sc ? guest::rd<uint32_t>(scene + L::kSceneState) : 0,
                  sc ? static_cast<unsigned long long>(guest::rd<uint64_t>(scene + L::kSceneHold)) : 0,
                  guest::rd<uint8_t>(gm + L::kStateSaveReady), guest::rd<uint8_t>(g_base + L::kWorldDirty));
    return b;
}

// The capture is complete: pack it on a worker thread.
void done(uint64_t tick) {
    std::map<std::string, std::vector<uint8_t>> files;
    uint64_t writes = 0;
    {
        std::lock_guard<std::mutex> lk(g_cap_mu);
        g_capturing = false;
        files.swap(g_cap);
        writes = g_cap_writes;
        g_cap_writes = 0;
    }
    const double took = now_s() - g_ask_s;
    g_phase = Phase::Idle;
    if (files.empty()) {   // a try like a start that never came (P7 run s12: an arrival scene's start raced the save's step 1)
        char why[160];
        std::snprintf(why, sizeof why, "the autosave ran but wrote no world file (%.2f s after the ask, %llu writes)", took,
                      static_cast<unsigned long long>(writes));
        fail(why);
        return;
    }
    g_tries = 0;
    proto::Snapshot s;
    s.id = g_next_id++;
    s.tick = static_cast<uint32_t>(tick);
    for (auto& [path, bytes] : files) s.files.push_back({path, std::move(bytes)});
    // H8/#1270: embed memory-only Dream Island state in snapshots taken on Dream Island so late joiners and Go followers restore it cleanly.
    if (g_base && dream::active(g_base)) {
        dream::State ds;
        if (dream::read_memory(g_base, &ds)) {
            s.files.push_back({dream::kSidecarPath, dream::encode_sidecar(ds)});
            NXLOG_I(kTag, "snapshot %u: embedded %s (%s)", s.id, dream::kSidecarPath, dream::describe(ds).c_str());
        }
    }
    NXLOG_I(kTag, "snapshot %u: the autosave is back at idle %.2f s after the ask; %zu files from %llu writes; packing", s.id, took, s.files.size(),
            static_cast<unsigned long long>(writes));
    std::thread([s = std::move(s), took, gen = g_gen]() mutable {
        Result r;
        r.ok = true;
        r.id = s.id;
        r.gen = gen;
        r.save_s = took;
        for (const proto::SnapshotFile& f : s.files) r.files.emplace_back(f.path, f.bytes.size());
        r.body = std::make_shared<const std::vector<uint8_t>>(proto::encode(s, &r.sizes));
        for (const auto& [p, n] : r.files) NXLOG_I(kTag, "snapshot %u: %s %zu bytes (as written)", r.id, p.c_str(), n);
        NXLOG_I(kTag, "snapshot %u: %zu bytes of files packed to %zu (%.1f%%) in %.1f ms", r.id, r.sizes.raw, r.sizes.packed,
                r.sizes.raw ? 100.0 * static_cast<double>(r.sizes.packed) / static_cast<double>(r.sizes.raw) : 0.0, r.sizes.ms);
        finish(std::move(r));
    }).detach();
}

}  // namespace

void start(uint64_t base) {
    g_base = base;
    fsapi::set_save_write_tap(&tap);
}

void stop() {
    fsapi::set_save_write_tap(nullptr);
    std::lock_guard<std::mutex> lk(g_cap_mu);
    g_capturing = false;
    g_cap.clear();
}

void ask(const std::string& why) {
    std::lock_guard<std::mutex> lk(g_mu);
    if (g_wanted) {
        g_why += ", " + why;
        return;
    }
    g_wanted = true;
    g_why = why;
    g_waited_logged = false;
    NXLOG_I(kTag, "snapshot: world save asked (%s)", why.c_str());
}

bool busy() {
    std::lock_guard<std::mutex> lk(g_mu);
    return g_wanted || g_phase != Phase::Idle;
}

bool take(Result* out) {
    std::lock_guard<std::mutex> lk(g_mu);
    if (!g_have) return false;
    *out = std::move(g_result);
    g_have = false;
    return true;
}

void game_frame(::Ctx* c, uint64_t tick) {
    const uint64_t gm = guest::deref(g_base + L::kGameState);
    if (!guest::ok(gm, L::kStateAutosaveFlags + 4)) return;
    const uint32_t step = guest::rd<uint32_t>(gm + L::kStateAutosave);
    const double t = now_s();
    if (g_phase == Phase::Asked) {
        if (step != 0) {
            g_phase = Phase::Running;
            g_phase_s = t;
            NXLOG_I(kTag, "snapshot: the autosave started (step %u) %.2f s after the ask", step, t - g_ask_s);
        } else if (t - g_phase_s > kStartSeconds) {
            fail("the autosave did not start within " + std::to_string(static_cast<int>(kStartSeconds)) + " s of the ask (flags " +
                 std::to_string(guest::rd<uint32_t>(gm + L::kStateAutosaveFlags)) + "; " + gate_state(c, gm) + ")");
        }
        return;
    }
    if (g_phase == Phase::Running) {
        if (step == 0) done(tick);
        else if (t - g_phase_s > kRunSeconds) fail("the autosave did not finish within " + std::to_string(static_cast<int>(kRunSeconds)) + " s (step " + std::to_string(step) + ")");
        return;
    }
    std::string why;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        if (!g_wanted) return;
        // The autosave ignores the ask while it is switched off (flags bit 0): the first seconds after a stage comes up (run P2b s2: off
        // 8 s after stage up, on 10 s later). Wait for it, at most kFlagsWaitSeconds, then ask anyway (the retries cover the rest).
        const bool enabled = (guest::rd<uint32_t>(gm + L::kStateAutosaveFlags) & 1) != 0;
        if (!g_waited_logged) g_wait_s = t;
        if (!players::world_up(g_base) || step != 0 || Backups::any_copying() || (!enabled && t - g_wait_s < kFlagsWaitSeconds)) {
            if (!g_waited_logged) {
                g_waited_logged = true;
                NXLOG_I(kTag, "snapshot: waiting for the world (%s), an idle autosave (step %u) and the autosave switched on (%s) before saving",
                        players::world_up(g_base) ? "up" : "not up yet", step, enabled ? "on" : "off");
            }
            return;
        }
        if (g_waited_logged) NXLOG_I(kTag, "snapshot: waited %.2f s for the world and the autosave (autosave %s)", t - g_wait_s, enabled ? "on" : "still off: asked anyway");
        g_waited_logged = false;   // a retry waits (and logs) afresh
        g_wanted = false;
        why = g_why;
    }
    const uint32_t flags = guest::rd<uint32_t>(gm + L::kStateAutosaveFlags);
    ++g_tries;
    {
        std::lock_guard<std::mutex> lk(g_cap_mu);
        g_cap.clear();
        g_cap_writes = 0;
        g_capturing = true;
    }
    regions::baseline(++g_gen);   // P6a: what a joiner of this save catches up from
    guest::wr<uint8_t>(g_base + L::kWorldDirty, 1);   // the autosave's step 1 stops when the world did not change
    guest::call(c, g_base + L::kAutosaveNow, gm + L::kStateAutosaveObj, 1, 0, 0, 0, guest::scratch(c));
    g_phase = Phase::Asked;
    g_ask_s = g_phase_s = t;
    NXLOG_I(kTag, "snapshot: autosave asked now for %s (flags 0x%x%s, tick %llu; %s)", why.c_str(), flags,
            (flags & 1) ? "" : ": the autosave is OFF, it may not start", static_cast<unsigned long long>(tick), gate_state(c, gm).c_str());
}

}  // namespace nxrt::games::pkp::world::server::snapshot
