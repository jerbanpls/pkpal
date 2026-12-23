// SPDX-License-Identifier: GPL-3.0-or-later
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "nxrt/config.h"
#include "nxrt/diag.h"
#include "nxrt/clock.h"
#include "nxrt/dispatch.h"
#include "nxrt/fault_guard.h"
#include "nxrt/ftrace.h"
#include "nxrt/game.h"
#include "nxrt/kernel.h"
#include "nxrt/perf_report.h"
#include "nxrt/log.h"
#include "nxrt/memory.h"
#include "nxrt/module.h"
#include "nxrt/svc.h"
#include "kernel_internal.h"
#include "poll_wait.h"
#include "svc_call.h"

namespace nxrt {
namespace {

using namespace kernel;

using svc_call::Answer;
using svc_call::Log;

constexpr DWORD kGuestAbortCode = 0xE0000003;              // the crash report knows it as the game's own abort (diag/crash.cpp)
constexpr int kLastCore = 7, kCoreDefault = -2, kCoreKeep = -3;
constexpr uint32_t kMostWaitHandles = 0x40;

const void* host(uint64_t addr) { return reinterpret_cast<const void*>(static_cast<uintptr_t>(addr)); }
unsigned long long U(uint64_t v) { return v; }

// The registered game's polling sleeps (nxrt/game.h PollSleep); none while [sched] poll_sleeps is off. Read once.
struct PollSleeps {
    const game::PollSleep* table = nullptr;
    uint32_t n = 0;
    uint64_t base = 0;
};
const PollSleeps& poll_sleeps() {
    static const PollSleeps t = [] {
        PollSleeps p;
        const game::Info& g = game::info();
        if (!g.poll_sleeps || !g.poll_sleep_count || !config_get_bool("sched", "poll_sleeps", true)) return p;
        p.table = g.poll_sleeps;
        p.n = g.poll_sleep_count;
        p.base = g.main_base;
        NXLOG_I("svc", "[sched] poll_sleeps: %u sleeps in the game's polling loops are shortened", p.n);
        return p;
    }();
    return t;
}

// [diag] yield_census (default off): every 10 s one line with the yield SVCs per second, all threads and the busiest six, and how many of
// them the back-off turned into sleeps. The counters always run (one relaxed store per yield on the thread's own object).
bool yield_census_on() {
    static const bool on = config_get_bool("diag", "yield_census", false);
    return on;
}
constexpr uint64_t kCensusPeriodNs = 10000000000ull;
std::atomic<uint64_t> g_census_next{0};
std::mutex g_census_lock;
uint64_t g_census_t0 = 0;   // under g_census_lock
void yield_census(uint64_t now) {
    if (now < g_census_next.load(std::memory_order_relaxed)) return;
    std::unique_lock<std::mutex> lk(g_census_lock, std::try_to_lock);
    if (!lk.owns_lock() || now < g_census_next.load(std::memory_order_relaxed)) return;
    g_census_next.store(now + kCensusPeriodNs, std::memory_order_relaxed);
    struct Row { uint64_t y; std::string name; };
    std::vector<Row> rows;
    uint64_t ty = 0;
    for (const auto& t : all_threads()) {
        const uint64_t y = t->yields.load(std::memory_order_relaxed);
        const uint64_t dy = y - t->yields_reported;
        t->yields_reported = y;
        if (!dy) continue;
        ty += dy;
        char h[16];
        std::snprintf(h, sizeof h, "0x%x", t->handle);
        rows.push_back({dy, t->name.empty() ? std::string(h) : t->name});
    }
    const uint64_t t0 = g_census_t0;
    g_census_t0 = now;
    if (!t0) return;   // the first call only takes the baseline
    const double secs = static_cast<double>(now - t0) / 1e9;
    std::sort(rows.begin(), rows.end(), [](const Row& a, const Row& b) { return a.y > b.y; });
    std::string top;
    for (size_t i = 0; i < rows.size() && i < 6; ++i) {
        char buf[96];
        std::snprintf(buf, sizeof buf, "%s%s %.0f/s", i ? ", " : "", rows[i].name.c_str(), rows[i].y / secs);
        top += buf;
    }
    NXLOG_I("svc", "yield census over %.1f s: %.0f yields/s in %zu threads%s%s", secs, ty / secs, rows.size(),
            top.empty() ? "" : "; busiest: ", top.c_str());
}

// A yield variant of SleepThread: counted, then a host yield.
void guest_yield(::Ctx* c) {
    GuestThread* t = this_thread();
    if (!t) return give_way();
    t->yields.store(t->yields.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
    if (yield_census_on()) yield_census(ft::now_ns());
    give_way();
}

// ---- threads ---------------------------------------------------------------------------------------------------------------------
Answer<1> create(uint64_t entry, uint64_t arg, uint64_t stack_top, int32_t prio, int32_t core) {
    if (prio < 0 || prio > 63) return kInvalidPriority;
    if (core != kCoreDefault && (core < 0 || core > kLastCore)) return kInvalidCoreId;
    ThreadSpec p;
    p.entry = entry;
    p.arg = arg;
    p.stack_top = stack_top;
    p.priority = prio;
    p.core = core;
    const uint32_t handle = create_thread(p);
    if (!handle) return kOutOfResource;
    return {kOk, handle};
}

// The span a sleep asked for at `ret` gets: a listed one its own, when that is shorter.
int64_t polling_sleep_ns(uint64_t ret, int64_t ns) {
    const PollSleeps& p = poll_sleeps();
    for (uint32_t i = 0; i < p.n; ++i)
        if (p.base + p.table[i].ret == ret) return p.table[i].ns < ns ? p.table[i].ns : ns;
    return ns;
}

void sleep_or_yield(::Ctx* c, int64_t ns) {
    if (ns >= 1000000) ns = polling_sleep_ns(lr(c), ns);   // the shortest a polling sleep in the game's table can be
    if (ns <= 0) guest_yield(c);
    else if (!poll_wait_sleep(*c, ns)) sleep_for(ns);
}

Answer<1> priority_of(uint32_t thread) {
    const auto t = object_as<GuestThread>(thread);
    if (!t) return kInvalidHandle;
    return {kOk, static_cast<uint32_t>(t->priority.load(std::memory_order_relaxed))};
}

uint32_t set_priority(uint32_t thread, int32_t prio) {
    const auto t = object_as<GuestThread>(thread);
    if (!t) return kInvalidHandle;
    return set_thread_priority(*t, prio) ? kOk : kInvalidPriority;
}

Answer<2> cores_of(uint32_t thread) {
    const auto t = object_as<GuestThread>(thread);
    if (!t) return kInvalidHandle;
    const Cores cores = t->cores.load(std::memory_order_relaxed);
    return {kOk, static_cast<uint32_t>(cores.preferred), cores.mask};
}

uint32_t set_cores(uint32_t thread, int32_t preferred, uint64_t mask) {
    const auto t = object_as<GuestThread>(thread);
    if (!t) return kInvalidHandle;
    if (preferred < kCoreKeep || preferred > kLastCore) return kInvalidCoreId;
    if (preferred == kCoreKeep) preferred = t->cores.load(std::memory_order_relaxed).preferred;
    return set_thread_cores(*t, preferred, mask) ? kOk : kInvalidCombination;   // no for an empty mask too
}

svc_call::Value current_core() { return {static_cast<uint32_t>(this_core())}; }
svc_call::Value tick() { return {clock::ticks()}; }

// ---- events and handles ------------------------------------------------------------------------------------------------------------
Answer<2> create_event() {
    const auto flag = std::make_shared<EventFlag>();
    const uint32_t first = add_handle(std::make_shared<EventEnd>(flag));
    const uint32_t second = first ? add_handle(std::make_shared<EventEnd>(flag)) : 0;
    if (second) return {kOk, first, second};
    close_handle(first);
    return kOutOfHandles;
}

// Runs `act` on the flag behind either handle of an event.
template <class Act>
uint32_t with_event(uint32_t handle, Act act) {
    const auto e = object_as<EventEnd>(handle);
    return e ? act(*e->flag) : kInvalidHandle;
}
uint32_t signal(uint32_t event) {
    return with_event(event, [](EventFlag& f) { return f.raise(), kOk; });
}
uint32_t clear(uint32_t event) {
    return with_event(event, [](EventFlag& f) { return f.lower(), kOk; });
}
uint32_t reset(uint32_t event) {
    return with_event(event, [](EventFlag& f) { return f.lower() ? kOk : kInvalidState; });
}

uint32_t close(uint32_t handle) {
    const bool pseudo = handle == kThisThread || handle == kThisProcess;
    if (pseudo || !object_of(handle)) return kInvalidHandle;
    close_handle(handle);
    return kOk;
}

// ---- waits: kernel_sync.cpp does them ---------------------------------------------------------------------------------------------------
Answer<1> wait_any(uint64_t list, uint32_t count, int64_t timeout_ns) {
    if (count > kMostWaitHandles) return kOutOfRange;
    uint32_t handles[kMostWaitHandles];
    // A guarded copy, not a question to the memory map: this call is among the most frequent and the map has locks.
    if (count && !fault_guarded([&] { std::memcpy(handles, host(list), count * sizeof handles[0]); })) return kInvalidPointer;
    int32_t index = -1;
    const uint32_t rc = wait_objects(handles, static_cast<int32_t>(count), timeout_ns, &index);
    return {rc, static_cast<uint32_t>(index)};
}

void signal_key(uint64_t key, int32_t count) { signal_condition(key, count); }

uint32_t accept() { return kOk; }                          // SetThreadActivity
void ignore() {}                                           // SynchronizePreemptionState

// ---- the end of the program ------------------------------------------------------------------------------------------------------------
// The return addresses found from x29 on: each frame record holds the next record's address and a return address.
std::string return_addresses(::Ctx* c) {
    constexpr int kMost = 24;
    struct Record {
        uint64_t next, ret;
    } r;
    std::string out;
    for (uint64_t at = fp(c), n = 0; n < kMost && mem::is_mapped(at, sizeof r); at = r.next, ++n) {
        std::memcpy(&r, host(at), sizeof r);
        char hex[24];
        std::snprintf(hex, sizeof hex, " %llx", U(r.ret));
        out += hex;
        if (r.next <= at) break;
    }
    return out;
}

void log_state() {
    std::istringstream report(detail::process_state_text());     // by lines: the log cuts a long message
    for (std::string line; std::getline(report, line);) NXLOG_I("svc", "%s", line.c_str());
}

// Not the normal way out: the other threads still run, and on Windows that way ends in an abort the launcher takes for a crash.
[[noreturn]] void terminate(UINT code) {
    TerminateProcess(GetCurrentProcess(), code);
    for (;;) Sleep(1000);
}

[[noreturn]] void die_as_guest_abort() {
    log_flush();
    RaiseException(kGuestAbortCode, EXCEPTION_NONCONTINUABLE, 0, nullptr);
    terminate(2);
}

void exit_process(::Ctx* c) {
    const GuestThread* t = this_thread();
    NXLOG_I("svc", "the game exits: thread %s, from %llx, frames%s", t ? t->name.c_str() : "(host)", U(lr(c)), return_addresses(c).c_str());
    log_state();
    perf::session_end();
    log_flush();
    terminate(0);
}

void guest_break(::Ctx* c, uint32_t reason, uint64_t arg, uint64_t size) {
    const bool notice = reason >> 31;
    char value[64] = "";
    if (size == sizeof(uint32_t) && mem::is_mapped(arg, size)) {   // the SDK's abort hands its result over like this, whatever the reason
        uint32_t v;
        std::memcpy(&v, host(arg), sizeof v);
        std::snprintf(value, sizeof value, ", value 0x%x (module %u, description %u)", v, v & 0x1FF, (v >> 9) & 0x1FFF);
    }
    NXLOG_AT(notice ? LogLevel::Info : LogLevel::Error, "svc", "the game %s: reason 0x%x, argument %llx (%llu bytes)%s, from %llx in f_%llx",
             notice ? "breaks, a notice only" : "aborts", reason, U(arg), U(size), value, U(lr(c)), U(guest_function_of(t_guest_svc_ret)));
    if (notice) return;
    log_state();
    die_as_guest_abort();
}

void return_from_exception(::Ctx* c, uint32_t result) {
    NXLOG_E("svc", "the game returns from an exception (0x%x) that it cannot have had, from %llx", result, U(lr(c)));
    die_as_guest_abort();
}

uint32_t debug_text(uint64_t addr, uint64_t length) {
    const size_t used = static_cast<size_t>(std::min<uint64_t>(length, 1024));
    if (used && !mem::is_mapped(addr, used)) return kInvalidPointer;
    std::string_view text(static_cast<const char*>(host(addr)), used);
    text = text.substr(0, text.find_last_not_of(std::string_view("\r\n\0", 3)) + 1);
    if (!text.empty()) NXLOG_I("guest", "%.*s", static_cast<int>(text.size()), text.data());
    return kOk;
}

using svc_call::entry;
constexpr svc_call::Entry kThreadCalls[] = {
    entry<0x07, exit_process>,
    entry<0x08, create, 1>,
    entry<0x09, start_thread>,
    entry<0x0A, end_thread>,
    entry<0x0B, sleep_or_yield>,
    entry<0x0C, priority_of, 1>,
    entry<0x0D, set_priority>,
    entry<0x0E, cores_of, 2>,
    entry<0x0F, set_cores, 0, Log::Refusals>,
    entry<0x10, current_core>,
    entry<0x11, signal>,
    entry<0x12, clear>,
    entry<0x16, close, 0, Log::Refusals>,                  // the SDK aborts on a refusal here
    entry<0x17, reset>,
    entry<0x18, wait_any, 1>,
    entry<0x19, cancel_object_wait>,
    entry<0x1A, lock_mutex>,
    entry<0x1B, unlock_mutex>,
    entry<0x1C, wait_condition>,
    entry<0x1D, signal_key>,
    entry<0x1E, tick>,
    entry<0x26, guest_break>,
    entry<0x27, debug_text>,
    entry<0x28, return_from_exception>,
    entry<0x32, accept>,
    entry<0x34, wait_address>,
    entry<0x35, signal_address>,
    entry<0x36, ignore>,
    entry<0x45, create_event>,
};
}  // namespace

void svc_register_thread_group() { svc_call::install(kThreadCalls); }

}  // namespace nxrt
