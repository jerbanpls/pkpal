// SPDX-License-Identifier: GPL-3.0-or-later
// [kernel] sync_wait: how a thread sleeps in these waits and how it is woken.
//   cv (default): on its own condition variable with g_k. The waker calls WakeConditionVariable with g_k held, and the woken thread
//     takes g_k again before it returns: a thread woken while the waker still holds g_k sleeps a second time, on the lock, and the
//     waker's release has to wake it again (Wine's SRW lock does not spin).
//   address: on its own park word (GuestThread::Wait::sleep_word) with the host's wait on an address (RtlWaitOnAddress, what Wine's condition variable is
//     made of). The waker sets the thread's wake flag and adds one to the word under g_k, and wakes the word after it released g_k
//     (release_k). A thread that finds its wake flag set returns without taking g_k: everything it reads was written before the flag.
//     Only a timeout takes g_k again, to leave the queues, and then checks the flag once more under it.
// Both keep the same queues, the same order of waiters and the same timeouts (whole milliseconds rounded up).
#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <functional>
#include <iterator>
#include <memory>
#include <mutex>
#include <string>
#include <atomic>
#include <vector>

#include "early_wake_internal.h"
#include "kernel_internal.h"
#include "nxrt/clock.h"
#include "nxrt/config.h"
#include "nxrt/gauge.h"
#include "nxrt/kernel.h"
#include "nxrt/log.h"
#include "nxrt/platform_facts.h"
#include "nxrt/qpc.h"

namespace nxrt::kernel {
namespace detail {

namespace {
SRWLOCK g_k = SRWLOCK_INIT;   // the "kernel lock": wait queues and wait state of every thread

static_assert(sizeof(CONDITION_VARIABLE) == sizeof(void*), "GuestThread::Wait::condition holds one CONDITION_VARIABLE");
CONDITION_VARIABLE* thread_cv(GuestThread& t) { return reinterpret_cast<CONDITION_VARIABLE*>(&t.wait.condition); }

// [kernel] sync_wait (above), [kernel] sync_spin_us, [diag] sync_stats; read once, at the first kernel sync call.
// sync_spin_us (200 at most; address only): before a thread blocks it watches its park word for that long in a pause loop. On a machine whose
// processors are all busy the spin takes time from a thread that has work, and on SMT from the sibling thread of its core.
// Defaults: Linux and Android wait on an address (the futex; the shim's condition variable woke a thread through a second sleep on the kernel
// lock), phones also spin 15 us first (some threads sleep and wake so often that the next wake is already near). Snapdragon 8 Gen 3,
// live A/B: the address and a 50 us spin +14.5 % fps, process CPU -4.5 % per frame (12 pairs); 15 us instead of 50 us: process CPU -8 to
// -9 % per frame at the same fps (two scenes, 8 pairs each); desktop Linux (address alone): +3.3 % fps. Windows (and so Proton) keeps cv.
// The span is the most a thread spins. Each thread adapts its own (sleep_locked): a wait without a wake during the spin halves the next
// spin, and one already under kSpinFloorNs goes to zero (block at once); a wake during the spin doubles it, up to the span. After every 16
// waits in a row without such a wake, the next one spins the full span again.
#if defined(__linux__)
constexpr const char* kSyncWaitDefault = "address";
#else
constexpr const char* kSyncWaitDefault = "cv";
#endif
constexpr int64_t kSyncSpinUsDefault = facts::kPhone ? 15 : 0;
constexpr int64_t kSpinFloorNs = 2000;
struct SyncCfg {
    bool address = false;
    int64_t spin_ns = 0;
    bool stats = false;
};
const SyncCfg& sync_cfg() {
    static const SyncCfg cfg = [] {
        SyncCfg c;
        const std::string m = config_get_str("kernel", "sync_wait", kSyncWaitDefault);
        const bool want = m == "address";
        c.address = want && address_wait_available();
        if (c.address) c.spin_ns = std::clamp<int64_t>(config_get_int("kernel", "sync_spin_us", kSyncSpinUsDefault), 0, 200) * 1000;
        c.stats = config_get_bool("diag", "sync_stats", false);
        if (c.address)
            NXLOG_I("kernel", "guest waits: on an address ([kernel] sync_wait = address): woken after the kernel lock is released, a woken thread returns without the lock; spin before blocking up to %lld us ([kernel] sync_spin_us)",
                    static_cast<long long>(c.spin_ns / 1000));
        else
            NXLOG_I("kernel", "guest waits: on a condition variable with the kernel lock ([kernel] sync_wait = %s%s)", m.c_str(),
                    want ? ": this ntdll has no RtlWaitOnAddress" : "");
        return c;
    }();
    return cfg;
}

// ---- [diag] sync_stats: every 10 s one line with the counts of the period and the time from a wake to the woken thread running ----
enum WaitKind { kWaitMutex, kWaitKey, kWaitAddr, kWaitKinds };   // ArbitrateLock, WaitProcessWideKeyAtomic, WaitForAddress
constexpr const char* kWaitKindName[kWaitKinds] = {"mutex", "key", "address"};
constexpr uint32_t kLatBoundUs[] = {5, 10, 15, 20, 30, 40, 60, 80, 120, 160, 240, 320, 500, 1000, 2000, 5000};
constexpr int kLatBuckets = static_cast<int>(std::size(kLatBoundUs)) + 1;   // the last one: over the last bound
struct SyncStats {
    std::atomic<uint64_t> waits[kWaitKinds]{};                 // waits that blocked (not the ones that returned at once)
    std::atomic<uint64_t> lat[kWaitKinds][kLatBuckets]{};      // wake to running, by kLatBoundUs
    std::atomic<uint64_t> lat_sum_ns[kWaitKinds]{}, lat_max_ns[kWaitKinds]{};
    std::atomic<uint64_t> timeouts{0}, sleeps{0}, spin_hits{0}, wakes{0}, wakes_late{0}, contended{0};
};
SyncStats g_stats;
constexpr uint64_t kStatsPeriodNs = 10000000000ull;
std::atomic<uint64_t> g_stats_next{0};
std::mutex g_stats_lock;
uint64_t g_stats_t0 = 0;   // under g_stats_lock

void stats_count(std::atomic<uint64_t>& n) { n.fetch_add(1, std::memory_order_relaxed); }

// The woken thread, back in its wait: the time since wake_thread set its wake flag.
void stats_latency(WaitKind kind, const GuestThread& t) {
    const uint64_t now = qpc::now_ns(), ns = now > t.wait.woken_at_ns ? now - t.wait.woken_at_ns : 0;
    int b = 0;
    while (b < kLatBuckets - 1 && ns > static_cast<uint64_t>(kLatBoundUs[b]) * 1000) b++;
    stats_count(g_stats.lat[kind][b]);
    g_stats.lat_sum_ns[kind].fetch_add(ns, std::memory_order_relaxed);
    uint64_t worst = g_stats.lat_max_ns[kind].load(std::memory_order_relaxed);
    while (ns > worst && !g_stats.lat_max_ns[kind].compare_exchange_weak(worst, ns, std::memory_order_relaxed)) {}
}

// Called without g_k, before a kernel sync call takes it. Counts added while the line is built fall into this period or the next.
void stats_tick() {
    const uint64_t now = qpc::now_ns();
    if (now < g_stats_next.load(std::memory_order_relaxed)) return;
    std::unique_lock<std::mutex> lk(g_stats_lock, std::try_to_lock);
    if (!lk.owns_lock() || now < g_stats_next.load(std::memory_order_relaxed)) return;
    g_stats_next.store(now + kStatsPeriodNs, std::memory_order_relaxed);
    const uint64_t t0 = g_stats_t0;
    g_stats_t0 = now;
    auto take = [](std::atomic<uint64_t>& n) { return n.exchange(0, std::memory_order_relaxed); };
    if (!t0) {   // the first call starts the first period
        for (int k = 0; k < kWaitKinds; k++) {
            take(g_stats.waits[k]), take(g_stats.lat_sum_ns[k]), take(g_stats.lat_max_ns[k]);
            for (auto& n : g_stats.lat[k]) take(n);
        }
        take(g_stats.timeouts), take(g_stats.sleeps), take(g_stats.spin_hits), take(g_stats.wakes), take(g_stats.wakes_late), take(g_stats.contended);
        return;
    }
    const double secs = static_cast<double>(now - t0) / 1e9;
    std::string line;
    char b[320];
    std::snprintf(b, sizeof b, "sync stats over %.1f s (sync_wait = %s), per second:", secs, sync_cfg().address ? "address" : "cv");
    line += b;
    for (int k = 0; k < kWaitKinds; k++) {
        std::snprintf(b, sizeof b, " %s waits %.0f", kWaitKindName[k], static_cast<double>(take(g_stats.waits[k])) / secs);
        line += b;
    }
    const double timeouts = static_cast<double>(take(g_stats.timeouts)), sleeps = static_cast<double>(take(g_stats.sleeps));
    const double spins = static_cast<double>(take(g_stats.spin_hits)), wakes = static_cast<double>(take(g_stats.wakes));
    const double late = static_cast<double>(take(g_stats.wakes_late)), contended = static_cast<double>(take(g_stats.contended));
    std::snprintf(b, sizeof b, ", timeouts %.0f, host sleeps %.0f, spin hits %.0f, wakes %.0f, park words woken after the lock %.0f, kernel lock found held %.0f; wake to running in us (n p50 p90 p99 max mean):",
        timeouts / secs, sleeps / secs, spins / secs, wakes / secs, late / secs, contended / secs);
    line += b;
    for (int k = 0; k < kWaitKinds; k++) {
        uint64_t h[kLatBuckets], n = 0;
        for (int b = 0; b < kLatBuckets; b++) n += h[b] = take(g_stats.lat[k][b]);
        const double sum = static_cast<double>(take(g_stats.lat_sum_ns[k])), worst = static_cast<double>(take(g_stats.lat_max_ns[k])) / 1e3;
        if (!n) {
            line += std::string(" ") + kWaitKindName[k] + " 0";
            continue;
        }
        // A percentile is the upper bound of the bucket it falls in (the period's longest for the last bucket).
        auto pct = [&](double p) {
            const uint64_t want = static_cast<uint64_t>(p * static_cast<double>(n - 1));
            uint64_t seen = 0;
            for (int b = 0; b < kLatBuckets - 1; b++)
                if ((seen += h[b]) > want) return static_cast<double>(kLatBoundUs[b]);
            return worst;
        };
        std::snprintf(b, sizeof b, " %s %llu %.0f %.0f %.0f %.0f %.1f", kWaitKindName[k], static_cast<unsigned long long>(n), pct(0.50), pct(0.90), pct(0.99), worst,
                      sum / static_cast<double>(n) / 1e3);
        line += b;
    }
    NXLOG_I("kernel", "%s", line.c_str());
}

// ---- the kernel lock ----
// Wake-ups put off until g_k is released (sync_wait = address): the park words kick() changed since g_k was taken. Under g_k.
constexpr int kMaxLateWakes = 32;
const std::atomic<uint32_t>* g_late_wakes[kMaxLateWakes];
int g_late_wake_n = 0;

// Releases g_k, then wakes the park words kick() noted. Every release of g_k after a kick goes through here (the samplers
// take g_k too, but never kick). A word is only named here, never read: its thread may already be gone.
void release_k() {
    const std::atomic<uint32_t>* words[kMaxLateWakes];
    const int n = g_late_wake_n;
    for (int i = 0; i < n; i++) words[i] = g_late_wakes[i];
    g_late_wake_n = 0;
    ReleaseSRWLockExclusive(&g_k);
    for (int i = 0; i < n; i++) address_wake_word(words[i]);
}

// g_k for one kernel call. A wait may hand it back released (sleep_locked with sync_wait = address): held() says which.
class KLock {
public:
    KLock() {
        if (sync_cfg().stats) stats_tick();
        lock();
    }
    ~KLock() {
        if (held_) unlock();
    }
    KLock(const KLock&) = delete;
    KLock& operator=(const KLock&) = delete;
    void lock() {
        if (!sync_cfg().stats) {
            AcquireSRWLockExclusive(&g_k);
        } else if (!TryAcquireSRWLockExclusive(&g_k)) {
            stats_count(g_stats.contended);
            AcquireSRWLockExclusive(&g_k);
        }
        held_ = true;
    }
    void unlock() {
        held_ = false;
        release_k();
    }
    bool held() const { return held_; }

private:
    bool held_ = false;
};

// The wake step, under g_k: ends the sleep of t, or its next one when t has not reached the host's wait yet (sleep_locked).
void kick(GuestThread& t) {
    if (!sync_cfg().address) {
        WakeConditionVariable(thread_cv(t));
        return;
    }
    t.wait.sleep_word.fetch_add(1, std::memory_order_release);
    if (g_late_wake_n == kMaxLateWakes) {
        address_wake_word(&t.wait.sleep_word);
        return;
    }
    g_late_wakes[g_late_wake_n++] = &t.wait.sleep_word;
    if (sync_cfg().stats) stats_count(g_stats.wakes_late);
}

// Monotonic nanoseconds of the console tick (virtual time under a virtual clock).
int64_t now_ns() { return static_cast<int64_t>(clock::now_ns()); }

// set_wait_hook: the host thread that runs a hook while it is blocked in a kernel wait, and the hook.
std::atomic<DWORD> g_blocked_tid{0};
std::atomic<void (*)()> g_blocked_fn{nullptr};

// One sleep of t (k held), for ms at most, ended by kick(t). cv: on t's condition variable, back with k held. address: on t's park word,
// read under k so that a kick after the release ends the wait at once; back with k released.
void host_sleep(KLock& k, GuestThread& t, DWORD ms) {
    const SyncCfg& c = sync_cfg();
    if (c.stats) stats_count(g_stats.sleeps);
    if (!c.address) {
        SleepConditionVariableSRW(thread_cv(t), &g_k, ms, 0);
        return;
    }
    const uint32_t seen = t.wait.sleep_word.load();
    k.unlock();
    if (c.spin_ns) {
        static thread_local int64_t tl_spin_ns = c.spin_ns;
        static thread_local uint32_t tl_misses = 0;   // waits in a row without a wake during the spin
        if (const int64_t span = ms == INFINITE ? tl_spin_ns : std::min<int64_t>(tl_spin_ns, static_cast<int64_t>(ms) * 1000000)) {
            const uint64_t until = qpc::now_ns() + static_cast<uint64_t>(span);
            do {
                for (int i = 0; i < 16; i++) {
                    if (t.wait.sleep_word.load(std::memory_order_relaxed) != seen) {
                        if (c.stats) stats_count(g_stats.spin_hits);
                        tl_misses = 0;
                        tl_spin_ns = std::min(c.spin_ns, tl_spin_ns * 2);
                        return;
                    }
                    YieldProcessor();
                }
            } while (qpc::now_ns() < until);
        }
        tl_spin_ns = ++tl_misses % 16 == 0 ? c.spin_ns : tl_spin_ns >= kSpinFloorNs ? tl_spin_ns / 2 : 0;
    }
    address_wait_word(&t.wait.sleep_word, seen, ms == INFINITE ? -1 : static_cast<int64_t>(ms) * 1000000);
}

// host_sleep, and on the thread set_wait_hook names the hook, with k released, once 10 ms have passed since it last ran. Counted from
// that run and across waits: neither wakes that come more often nor a loop of short waits keep the hook from running. Every caller loops
// and re-checks its condition, so a wake that comes while the hook runs is not lost.
void sleep_locked(KLock& k, GuestThread& t, DWORD ms) {
    void (*fn)() = g_blocked_fn.load(std::memory_order_acquire);
    if (!fn || GetCurrentThreadId() != g_blocked_tid.load(std::memory_order_relaxed)) {
        host_sleep(k, t, ms);
        return;
    }
    constexpr uint64_t kHookPeriodNs = 10000000;
    static thread_local uint64_t tl_hook_due = 0;
    const uint64_t now = qpc::now_ns();
    host_sleep(k, t, std::min(ms, now < tl_hook_due ? static_cast<DWORD>((tl_hook_due - now - 1) / 1000000 + 1) : DWORD{1}));
    if (qpc::now_ns() < tl_hook_due) return;
    const bool held = k.held();
    if (held) k.unlock();
    fn();
    tl_hook_due = qpc::now_ns() + kHookPeriodNs;
    if (held) k.lock();
}

// ---- the wait queues ----
// All under g_k, in the order of arrival. A thread is in at most one of them, and in none once its wake flag is set.
struct Waiter {
    uint64_t addr;   // the word waited on (0 in g_sync_waiters)
    GuestThread* t;
};
using WaitQueue = std::vector<Waiter>;

// Room for more threads than the game has, so a wait does not allocate. Never destroyed: game threads may still wait while the program's
// statics go.
WaitQueue& new_queue() {
    auto& q = *new WaitQueue;
    q.reserve(256);
    return q;
}
WaitQueue& g_sync_waiters = new_queue();    // WaitSynchronization
WaitQueue& g_mutex_waiters = new_queue();   // ArbitrateLock, and condition waiters that were signalled while their mutex was taken
WaitQueue& g_cv_waiters = new_queue();      // WaitProcessWideKeyAtomic, until signalled
WaitQueue& g_addr_waiters = new_queue();    // WaitForAddress

int waiters_on(const WaitQueue& q, uint64_t addr) {
    return static_cast<int>(std::count_if(q.begin(), q.end(), [addr](const Waiter& w) { return w.addr == addr; }));
}

struct Taken {
    GuestThread* t = nullptr;   // null: nobody waits on the word
    int left = 0;           // how many still do
};
// Takes the next waiter of a word out of its queue: the best priority as it is now, the first to come among equals.
Taken take_next(WaitQueue& q, uint64_t addr) {
    auto best = q.end();
    int n = 0;
    for (auto it = q.begin(); it != q.end(); ++it) {
        if (it->addr != addr) continue;
        if (n++ == 0 || it->t->priority.load(std::memory_order_relaxed) < best->t->priority.load(std::memory_order_relaxed)) best = it;
    }
    if (!n) return {};
    GuestThread* t = best->t;
    q.erase(best);
    return {t, n - 1};
}

bool leave_queue(WaitQueue& q, const GuestThread& t) {
    const auto it = std::find_if(q.begin(), q.end(), [&t](const Waiter& w) { return w.t == &t; });
    if (it == q.end()) return false;
    q.erase(it);
    return true;
}

// ---- waits that end with the wake flag (mutex, key, address) ----
bool aligned(uint64_t addr) { return (addr & 3) == 0; }

// A word of the game. Its threads change it without g_k; the default order (sequentially consistent) is what the SDK's own checks of a
// condition word rely on.
std::atomic<uint32_t>& guest_word(uint64_t addr) { return *reinterpret_cast<std::atomic<uint32_t>*>(addr); }

// The calling thread's object. A host thread that is not a game thread gets one of its own.
GuestThread& self() {
    if (GuestThread* t = this_thread()) return *t;
    struct StandIn {
        GuestThread t;
        ~StandIn() { KLock k; }   // a waker may touch the object until it releases g_k
    };
    static thread_local const auto own = std::make_unique<StandIn>();
    return own->t;
}

constexpr int64_t kForever = INT64_MAX;

int64_t deadline_after(int64_t timeout_ns) {
    if (timeout_ns < 0) return kForever;
    const int64_t now = now_ns();
    return timeout_ns < kForever - now ? now + timeout_ns : kForever;
}

// What is left until the deadline as a host timeout: whole milliseconds, rounded up; 0 when the time is gone.
DWORD ms_left(int64_t deadline) {
    if (deadline == kForever) return INFINITE;
    const int64_t left = deadline - now_ns();
    if (left <= 0) return 0;
    return static_cast<DWORD>(std::min<int64_t>((left - 1) / 1000000 + 1, 0x7FFFFFFE));
}

// Under g_k, with t out of every queue and the word of its wait written: ends the wait. After the flag t may run, so nothing it reads is
// written later.
void wake_thread(GuestThread& t) {
    if (sync_cfg().stats) {
        stats_count(g_stats.wakes);
        t.wait.woken_at_ns = qpc::now_ns();
    }
    t.wait.woken.store(true, std::memory_order_release);
    kick(t);
}

// Before t enters a queue, in the same hold of g_k.
void begin_wait(GuestThread& t, uint32_t tag) {
    t.wait.woken.store(false, std::memory_order_relaxed);
    t.wait.tag = tag;
}

// Sleeps until wake_thread(t); k is held and t is in its queue since the same hold. True: woken, k held or not, t in no queue. False: the
// time is gone and nobody woke t; k is held and t still in a queue, which the caller leaves before it lets k go.
bool wait_for_wake(KLock& k, GuestThread& t, WaitKind kind, int64_t deadline) {
    const bool stats = sync_cfg().stats;
    for (bool first = true;; first = false) {
        if (t.wait.woken.load(std::memory_order_acquire)) break;
        const DWORD ms = ms_left(deadline);
        if (!k.held()) {
            k.lock();
            if (t.wait.woken.load(std::memory_order_relaxed)) break;   // woken since the look above
        }
        if (!ms) {
            if (stats) stats_count(g_stats.timeouts);
            return false;
        }
        if (first && stats) stats_count(g_stats.waits[kind]);
        sleep_locked(k, t, ms);
    }
    if (stats) stats_latency(kind, t);
    return true;
}

// Under g_k: the mutex goes to its next waiter, or becomes free.
void release_mutex(uint64_t mutex) {
    const Taken next = take_next(g_mutex_waiters, mutex);
    if (!next.t) {
        guest_word(mutex).store(0);
        return;
    }
    guest_word(mutex).store(next.t->wait.tag | (next.left ? kWaitersBit : 0));
    wake_thread(*next.t);
}

// Under g_k, for a signalled condition waiter that has left its key: it wakes with the mutex, or waits on for the mutex's release.
void acquire_for(GuestThread& t) {
    std::atomic<uint32_t>& mutex = guest_word(t.wait.mutex);
    uint32_t v = mutex.load();
    while (!mutex.compare_exchange_weak(v, v ? v | kWaitersBit : t.wait.tag)) {}
    if (v) g_mutex_waiters.push_back({t.wait.mutex, &t});
    else wake_thread(t);
}

// Under g_k: every thread in WaitSynchronization looks at its objects again.
void wake_object_waiters() {
    for (const Waiter& w : g_sync_waiters) kick(*w.t);
}
}  // namespace

void mark_ended(GuestThread& t) {
    KLock k;   // taken in any case: a waker of t may still hold it and touch t
    t.stage.store(GuestThread::Stage::Ended, std::memory_order_relaxed);
    wake_object_waiters();
}
}  // namespace detail

using namespace detail;

uint32_t lock_mutex(uint32_t owner_handle, uint64_t addr, uint32_t tag) {
    if (!aligned(addr)) return kInvalidAddress;
    GuestThread& t = self();
    KLock k;
    if (guest_word(addr).load() != (owner_handle | kWaitersBit)) return kOk;   // the owner let go meanwhile: the game tries again
    begin_wait(t, tag);
    g_mutex_waiters.push_back({addr, &t});
    wait_for_wake(k, t, kWaitMutex, kForever);
    return kOk;
}

uint32_t unlock_mutex(uint64_t addr) {
    if (!aligned(addr)) return kInvalidAddress;
    KLock k;
    release_mutex(addr);
    return kOk;
}

uint32_t wait_condition(uint64_t mutex, uint64_t key, uint32_t tag, int64_t timeout_ns) {
    if (!aligned(mutex) || !aligned(key)) return kInvalidAddress;
    GuestThread& t = self();
    const int64_t deadline = deadline_after(timeout_ns);
    KLock k;
    begin_wait(t, tag);
    t.wait.mutex = mutex;
    g_cv_waiters.push_back({key, &t});
    // The key before the mutex: whoever gets the mutex reads the key in game code and signals only when it is not 0.
    guest_word(key).store(1);
    release_mutex(mutex);
    if (wait_for_wake(k, t, kWaitKey, deadline)) return kOk;
    if (!leave_queue(g_cv_waiters, t)) leave_queue(g_mutex_waiters, t);   // signalled, but the mutex did not come in time
    if (!waiters_on(g_cv_waiters, key)) guest_word(key).store(0);
    return kTimedOut;
}

uint32_t signal_condition(uint64_t key, int32_t count) {
    if (!aligned(key)) return kInvalidAddress;
    KLock k;
    Taken next;
    for (int32_t n = 0; count <= 0 || n < count; n++) {
        next = take_next(g_cv_waiters, key);
        if (!next.t) break;
        acquire_for(*next.t);
    }
    if (!next.left) guest_word(key).store(0);
    return kOk;
}

uint32_t wait_address(uint64_t addr, uint32_t arb_type, int32_t value, int64_t timeout_ns) {
    if (!aligned(addr)) return kInvalidAddress;
    if (arb_type > 2) return kInvalidEnum;
    GuestThread& t = self();
    const int64_t deadline = deadline_after(timeout_ns);
    KLock k;
    std::atomic<uint32_t>& word = guest_word(addr);
    uint32_t v = word.load();
    do {
        if (arb_type == 2 ? v != static_cast<uint32_t>(value) : static_cast<int32_t>(v) >= value) return kInvalidState;
    } while (arb_type == 1 && !word.compare_exchange_weak(v, v - 1));
    begin_wait(t, 0);
    g_addr_waiters.push_back({addr, &t});
    if (wait_for_wake(k, t, kWaitAddr, deadline)) return kOk;
    leave_queue(g_addr_waiters, t);
    return kTimedOut;
}

uint32_t signal_address(uint64_t addr, uint32_t signal_type, int32_t value, int32_t count) {
    if (!aligned(addr)) return kInvalidAddress;
    if (signal_type > 2) return kInvalidEnum;
    KLock k;
    if (signal_type != 0) {
        uint32_t expected = static_cast<uint32_t>(value), to = expected + 1;
        if (signal_type == 2)
            if (const int waiting = waiters_on(g_addr_waiters, addr)) to = count <= 0 ? expected - 2 : waiting <= count ? expected - 1 : expected;
        if (!guest_word(addr).compare_exchange_strong(expected, to)) return kInvalidState;
    }
    for (int32_t n = 0; count <= 0 || n < count; n++) {
        const Taken next = take_next(g_addr_waiters, addr);
        if (!next.t) break;
        wake_thread(*next.t);
    }
    return kOk;
}

namespace {
void log_object_wait(const GuestThread& t, const uint32_t* handles, int32_t count, int64_t timeout_ns) {
    std::string list;
    char b[16];
    for (int32_t i = 0; i < count; i++) {
        std::snprintf(b, sizeof b, " 0x%x", handles[i]);
        list += b;
    }
    NXLOG_D("kernel", "thread %llu waits on %d objects:%s, for %lld ns", static_cast<unsigned long long>(t.id), count, list.c_str(),
            static_cast<long long>(timeout_ns));
}
}  // namespace

uint32_t wait_objects(const uint32_t* handles, int32_t count, int64_t timeout_ns, int32_t* index_out) {
    constexpr int32_t kMaxObjects = 0x40;
    if (count < 0 || count > kMaxObjects) return kOutOfRange;
    std::shared_ptr<KernelObject> objects[kMaxObjects];   // before the lock, so the references go after it is released
    for (int32_t i = 0; i < count; i++) {
        objects[i] = object_of(handles[i]);
        if (objects[i]) continue;
        if (index_out) *index_out = -1;
        return kInvalidHandle;
    }
    GuestThread& t = self();
    const int64_t deadline = deadline_after(timeout_ns);
    bool log_block = log_enabled(LogLevel::Debug);
    KLock k;
    g_sync_waiters.push_back({0, &t});   // before the first look, until the return: a notify from here on ends the sleep
    const auto done = [&t](uint32_t result) {
        leave_queue(g_sync_waiters, t);
        return result;
    };
    for (;;) {
        if (t.wait.cancelled) {
            t.wait.cancelled = false;
            return done(kCancelled);
        }
        for (int32_t i = 0; i < count; i++) {
            if (!objects[i]->ready()) continue;
            if (index_out) *index_out = i;
            return done(kOk);
        }
        const DWORD ms = ms_left(deadline);
        if (!ms) return done(kTimedOut);
        if (log_block) {   // without the lock, so everything is looked at again
            log_block = false;
            k.unlock();
            log_object_wait(t, handles, count, timeout_ns);
        } else {
            sleep_locked(k, t, ms);
        }
        if (!k.held()) k.lock();
    }
}

uint32_t cancel_object_wait(uint32_t thread_handle) {
    const auto t = object_as<GuestThread>(thread_handle);   // before the lock, so the reference goes after it is released
    if (!t) return kInvalidHandle;
    KLock k;
    t->wait.cancelled = true;
    if (std::any_of(g_sync_waiters.begin(), g_sync_waiters.end(), [&t](const Waiter& w) { return w.t == t.get(); })) kick(*t);
    return kOk;
}

void objects_changed() {
    KLock k;   // taken even when nobody waits: a waiter has either seen the flag set before this call or is in the queue now
    wake_object_waiters();
}

namespace detail {
void (*wait_hook_here())() {
    void (*fn)() = g_blocked_fn.load(std::memory_order_acquire);
    return fn && GetCurrentThreadId() == g_blocked_tid.load(std::memory_order_relaxed) ? fn : nullptr;
}
}  // namespace detail

void set_wait_hook(uint32_t host_tid, void (*fn)()) {
    g_blocked_tid.store(host_tid, std::memory_order_relaxed);
    g_blocked_fn.store(fn, std::memory_order_release);
}

std::string waiting_threads_report() {
    if (!TryAcquireSRWLockExclusive(&g_k)) return "guest waits: the kernel lock is taken\n";
    std::string out = "guest waits:\n";
    const auto add = [&out](const char* kind, const WaitQueue& q) {
        for (const Waiter& w : q) {
            char b[256];
            std::snprintf(b, sizeof b, "  %s: %.64s (id %llu) at 0x%llx, word 0x%x, tag 0x%x%s\n", kind, w.t->name.c_str(), static_cast<unsigned long long>(w.t->id),
                          static_cast<unsigned long long>(w.addr), guest_word(w.addr).load(std::memory_order_relaxed), w.t->wait.tag,
                          w.t->wait.woken.load(std::memory_order_relaxed) ? ", marked woken" : ", not woken");
            out += b;
        }
    };
    add("address wait", g_addr_waiters);
    add("process-wide key", g_cv_waiters);
    add("mutex hand-over", g_mutex_waiters);
    out += "  threads waiting on objects: " + std::to_string(g_sync_waiters.size()) + "\n";
    ReleaseSRWLockExclusive(&g_k);   // plain: nobody was woken
    return out;
}

// ---- gauges (include/nxrt/gauge.h): wait-queue lengths ----
namespace {

// Length of one wait queue under the kernel lock. The sampler never waits for the kernel lock: -1 while a thread holds it.
int64_t queue_len(const WaitQueue& v) {
    if (!TryAcquireSRWLockExclusive(&g_k)) return -1;
    const int64_t n = static_cast<int64_t>(v.size());
    ReleaseSRWLockExclusive(&g_k);
    return n;
}

GaugeHook gauge_wait_sync("kernel.waiters_sync", [] { return queue_len(g_sync_waiters); });
GaugeHook gauge_wait_mutex("kernel.waiters_mutex", [] { return queue_len(g_mutex_waiters); });
GaugeHook gauge_wait_cv("kernel.waiters_cv", [] { return queue_len(g_cv_waiters); });
GaugeHook gauge_wait_addr("kernel.waiters_addr", [] { return queue_len(g_addr_waiters); });
}  // namespace

}  // namespace nxrt::kernel
