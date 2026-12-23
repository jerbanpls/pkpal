// SPDX-License-Identifier: GPL-3.0-or-later
// Game layer: the parallel job pool wakes only the workers it needs (phones).
//
// The game splits its per-frame loops into jobs for a pool of five workers: it wakes all five, whatever the number of jobs, and then
// sleeps until all are done. On a phone every wake-up is slow and the workers share few fast cores with the render threads.
//
// With these hooks the thread that waits takes jobs too, and the start wakes one worker for each other job, five at most. Jobs are
// claimed by the game's own worker function with an atomic add, so each still runs exactly once. The two callers that work on between the
// start and the wait get a worker for every job, as nobody helps until they wait.
// A worker that is not woken keeps its "done" event signalled, from its last round or from when it was made, so waiting for it returns
// at once.
// Only the common pool is handled: the job functions of the others may need the larger stacks their own workers have.
#include "core/pkp_job_pool.h"
#include "core/pkp_game_version.h"
#include "core/pkp_guest.h"

#include <algorithm>
#include <atomic>

#include "nxrt/platform_facts.h"

namespace nxrt::games::pkp {
namespace {

using guest::rd;
using guest::wr;

// Offsets in main of 3.0.0 only (install), so without M().
constexpr uint64_t kStart = 0x1284de0;      // entry: starts the jobs of the pool in x0
constexpr uint64_t kWait = 0x1284d40;       // entry: waits for the pool in x0
constexpr uint64_t kWorker = 0x1284be0;     // a worker's job loop, x0 = the pool
constexpr uint64_t kWakeOne = 0x15189c;     // x0 = a worker's slot, x1 = the pool
constexpr uint64_t kWaitOne = 0x151890;     // x0 = a worker's slot
constexpr uint64_t kWorksOn[] = {0x2b0348, 0x268114};   // the return addresses of the callers that work on before they wait
constexpr uint64_t kSlot = 56;              // the pool starts with its workers' slots
constexpr uint64_t kCapacity = 0x128, kCount = 0x12c, kWorkers = 0x130, kNext = 0x134;   // u32: most jobs, jobs, workers, next job
constexpr uint64_t kIdle = 0x138;           // u8: waited for
constexpr uint32_t kCommonCapacity = 15700, kCommonWorkers = 5;

uint64_t g_base = 0;
std::atomic<uint32_t> g_woken{kCommonWorkers};   // by the last start; all of them when the game's own start ran
std::atomic<bool> g_wait_seen{false};            // the wait's hook runs in this library: without it nobody would do the waiting thread's job

bool common(uint64_t pool) { return rd<uint32_t>(pool + kCapacity) == kCommonCapacity && rd<uint32_t>(pool + kWorkers) == kCommonWorkers; }

int hook_start(::Ctx* c, uint64_t, void*) {
    const uint64_t pool = c->x[0];
    if (!common(pool) || !g_wait_seen.load(std::memory_order_relaxed)) return 0;
    const uint32_t jobs = static_cast<uint32_t>(std::max(rd<int32_t>(pool + kCount), 0));
    const bool works_on = std::ranges::any_of(kWorksOn, [&](uint64_t lr) { return c->x[30] == g_base + lr; });
    const uint32_t woken = std::min(works_on || !jobs ? jobs : jobs - 1, kCommonWorkers);
    wr<uint8_t>(pool + kIdle, 0);
    wr<uint32_t>(pool + kNext, 0);
    g_woken.store(woken, std::memory_order_relaxed);
    for (uint32_t i = 0; i < woken; ++i) guest::call(c, g_base + kWakeOne, pool + i * kSlot, pool);
    return 1;
}

int hook_wait(::Ctx* c, uint64_t, void*) {
    const uint64_t pool = c->x[0];
    if (!common(pool) || rd<uint8_t>(pool + kIdle)) return 0;
    g_wait_seen.store(true, std::memory_order_relaxed);
    guest::call(c, g_base + kWorker, pool);
    const uint32_t woken = g_woken.exchange(kCommonWorkers, std::memory_order_relaxed);
    for (uint32_t i = 0; i < woken; ++i) guest::call(c, g_base + kWaitOne, pool + i * kSlot);
    wr<uint32_t>(pool + kCount, 0);
    wr<uint8_t>(pool + kIdle, 1);
    return 1;
}

void install(const FeatureInstall& in) {
    if constexpr (facts::kPhone) {
        g_base = in.base;
        g_woken.store(kCommonWorkers, std::memory_order_relaxed);
        in.hooks.add_entry(in.base + kWait, &hook_wait);   // first: it also ends a round the game started
        in.hooks.add_entry(in.base + kStart, &hook_start);
    }
}

}  // namespace

const Feature kJobPoolFeature = {.name = "job_pool", .install = &install};

}  // namespace nxrt::games::pkp
