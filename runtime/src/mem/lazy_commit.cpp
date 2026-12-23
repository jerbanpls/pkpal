// SPDX-License-Identifier: GPL-3.0-or-later
// Lazy heap commit (lazy_commit.h).
#include "lazy_commit.h"

#include "nxrt/config.h"
#include "nxrt/gauge.h"
#include "nxrt/log.h"
#include "nxrt/memory.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <memory>
#include <mutex>
#include <string>

namespace nxrt::mem::lazy {
namespace {

constexpr const char* kTag = "mem";
constexpr uint64_t kBlockPages = kAllocGranularity / kPage;   // a fault commits its 64 KiB block (16 pages): fewer faults, same charge order

std::atomic<bool> g_on{false};
uint64_t g_base = 0, g_pages = 0;                           // set once before g_on
std::unique_ptr<std::atomic<uint64_t>[]> g_lazy, g_host;    // one bit per page: committed for the guest only / committed for real
std::mutex g_mu;                                            // materialize: host commit + bit changes
std::atomic<uint64_t> g_pending{0};                         // lazy pages
std::atomic<uint64_t> g_faults{0}, g_touched{0}, g_logged_gib{0};
#if defined(_WIN32)
PVOID g_veh = nullptr;
#endif

GaugeHook gauge_pending("mem.heap_lazy_pending", [] { return static_cast<int64_t>(g_pending.load(std::memory_order_relaxed) * kPage); });
GaugeHook gauge_faults("mem.heap_lazy_faults", [] { return static_cast<int64_t>(g_faults.load(std::memory_order_relaxed)); });

uint64_t bit(uint64_t p) { return uint64_t{1} << (p & 63); }
bool test(const std::unique_ptr<std::atomic<uint64_t>[]>& bm, uint64_t p) { return (bm[p >> 6].load(std::memory_order_acquire) & bit(p)) != 0; }

// One run of lazy pages [a, b) committed for real (g_mu held).
bool commit_run(uint64_t a, uint64_t b) {
    if (!VirtualAlloc(reinterpret_cast<void*>(g_base + a * kPage), static_cast<SIZE_T>((b - a) * kPage), MEM_COMMIT, PAGE_READWRITE)) {
        const DWORD e = GetLastError();
        NXLOG_E(kTag, "lazy commit: committing heap pages [0x%llx, +0x%llx) failed, error %lu%s", static_cast<unsigned long long>(a * kPage),
                static_cast<unsigned long long>((b - a) * kPage), static_cast<unsigned long>(e),
                e == ERROR_COMMITMENT_LIMIT ? " (Windows' commit limit: RAM plus page file is used up)" : "");
        return false;
    }
    for (uint64_t p = a; p < b; ++p) {
        g_host[p >> 6].fetch_or(bit(p), std::memory_order_acq_rel);
        g_lazy[p >> 6].fetch_and(~bit(p), std::memory_order_acq_rel);
    }
    g_pending.fetch_sub(b - a, std::memory_order_relaxed);
    const uint64_t touched = g_touched.fetch_add(b - a, std::memory_order_relaxed) + (b - a);
    const uint64_t gib = (touched * kPage) >> 30;
    uint64_t was = g_logged_gib.load(std::memory_order_relaxed);
    if (gib > was && g_logged_gib.compare_exchange_strong(was, gib))
        NXLOG_I(kTag, "lazy commit: %llu MiB of the heap committed on touch so far (%llu MiB still uncharged, %llu faults)",
                static_cast<unsigned long long>((touched * kPage) >> 20), static_cast<unsigned long long>((g_pending.load() * kPage) >> 20),
                static_cast<unsigned long long>(g_faults.load()));
    return true;
}

#if defined(_WIN32)
// The first access to a lazy page: commit its block and run the access again. A page another thread committed between the fault and
// here is accessible now: run it again too. Anything else is not ours (a real fault, a page the write tracker armed).
LONG CALLBACK on_fault(EXCEPTION_POINTERS* ep) {
    if (!g_on.load(std::memory_order_acquire) || ep->ExceptionRecord->ExceptionCode != EXCEPTION_ACCESS_VIOLATION ||
        ep->ExceptionRecord->NumberParameters < 2)
        return EXCEPTION_CONTINUE_SEARCH;
    const uint64_t addr = ep->ExceptionRecord->ExceptionInformation[1];
    if (addr < g_base || addr >= g_base + g_pages * kPage) return EXCEPTION_CONTINUE_SEARCH;
    const uint64_t p = (addr - g_base) / kPage;
    const bool write = ep->ExceptionRecord->ExceptionInformation[0] == 1;
    {
        std::lock_guard lk(g_mu);
        if (test(g_lazy, p)) {
            g_faults.fetch_add(1, std::memory_order_relaxed);
            const uint64_t b0 = p - p % kBlockPages, b1 = std::min(g_pages, b0 + kBlockPages);
            for (uint64_t q = b0; q < b1;) {
                if (!test(g_lazy, q)) { ++q; continue; }
                uint64_t e = q;
                while (e < b1 && test(g_lazy, e)) ++e;
                if (!commit_run(q, e)) return EXCEPTION_CONTINUE_SEARCH;   // logged; the crash handler takes it from here
                q = e;
            }
            return EXCEPTION_CONTINUE_EXECUTION;
        }
        if (!test(g_host, p)) return EXCEPTION_CONTINUE_SEARCH;
    }
    MEMORY_BASIC_INFORMATION mbi{};
    if (VirtualQuery(reinterpret_cast<void*>(addr), &mbi, sizeof mbi) != sizeof mbi || mbi.State != MEM_COMMIT) return EXCEPTION_CONTINUE_SEARCH;
    const DWORD pr = mbi.Protect & 0xff;
    const bool ok = write ? (pr == PAGE_READWRITE || pr == PAGE_EXECUTE_READWRITE) : (pr != PAGE_NOACCESS && !(mbi.Protect & PAGE_GUARD));
    return ok ? EXCEPTION_CONTINUE_EXECUTION : EXCEPTION_CONTINUE_SEARCH;
}
#endif

}  // namespace

bool start(uint64_t base, uint64_t pages) {
#if defined(_WIN32)
    const std::string mode = config_get_str("memory", "lazy_commit", "auto");
    const bool null_gfx = config_get_str("boot", "gfx", "") == "null";
    if (mode == "off") return false;
    if (mode != "on" && mode != "auto") NXLOG_W(kTag, "[memory] lazy_commit = '%s' is not auto, on or off: auto", mode.c_str());
    if (mode != "on" && !null_gfx) return false;   // auto: only a process that renders nothing (lazy_commit.h)
    g_base = base;
    g_pages = pages;
    g_lazy.reset(new std::atomic<uint64_t>[(pages + 63) / 64]());
    g_host.reset(new std::atomic<uint64_t>[(pages + 63) / 64]());
    g_pending.store(0);
    g_faults.store(0);
    g_touched.store(0);
    g_logged_gib.store(0);
    if (!g_veh) g_veh = AddVectoredExceptionHandler(1, on_fault);
    if (!g_veh) {
        NXLOG_W(kTag, "lazy commit: AddVectoredExceptionHandler failed: the heap is committed whole");
        return false;
    }
    g_on.store(true, std::memory_order_release);
    NXLOG_I(kTag, "lazy commit on ([memory] lazy_commit = %s, [boot] gfx = %s): heap pages are charged on first touch, 64 KiB at a time",
            mode.c_str(), null_gfx ? "null" : "a GPU (pool imports and write-watch arms commit their range first)");
    return true;
#else
    (void)base;
    (void)pages;
    return false;
#endif
}

void stop() {
    g_on.store(false, std::memory_order_release);
    std::lock_guard lk(g_mu);
    g_lazy.reset();
    g_host.reset();
    g_pages = 0;
    g_pending.store(0);
}

bool on() { return g_on.load(std::memory_order_acquire); }

void mark(uint64_t p0, uint64_t p1) {
    std::lock_guard lk(g_mu);
    uint64_t n = 0;
    for (uint64_t p = p0; p < p1 && p < g_pages; ++p) {
        if (test(g_lazy, p) || test(g_host, p)) continue;
        g_lazy[p >> 6].fetch_or(bit(p), std::memory_order_acq_rel);
        ++n;
    }
    g_pending.fetch_add(n, std::memory_order_relaxed);
}

bool lazy(uint64_t p) { return p < g_pages && test(g_lazy, p); }
bool host(uint64_t p) { return p < g_pages && test(g_host, p); }

void set_host(uint64_t p0, uint64_t p1) {
    for (uint64_t p = p0; p < p1 && p < g_pages; ++p) g_host[p >> 6].fetch_or(bit(p), std::memory_order_acq_rel);
}

uint64_t forget(uint64_t p0, uint64_t p1) {
    std::lock_guard lk(g_mu);
    uint64_t n = 0;
    for (uint64_t p = p0; p < p1 && p < g_pages; ++p) {
        if (!test(g_lazy, p)) continue;
        g_lazy[p >> 6].fetch_and(~bit(p), std::memory_order_acq_rel);
        ++n;
    }
    g_pending.fetch_sub(n, std::memory_order_relaxed);
    return n;
}

bool materialize_pages(uint64_t p0, uint64_t p1) {
    if (!on()) return true;
    std::lock_guard lk(g_mu);
    p1 = std::min(p1, g_pages);
    for (uint64_t q = p0; q < p1;) {
        if (!test(g_lazy, q)) { ++q; continue; }
        uint64_t e = q;
        while (e < p1 && test(g_lazy, e)) ++e;
        if (!commit_run(q, e)) return false;
        q = e;
    }
    return true;
}

void materialize(const void* p, uint64_t n) {
    if (!n || !on()) return;
    const uint64_t a = reinterpret_cast<uint64_t>(p), end = g_base + g_pages * kPage;
    if (a >= end || a + n <= g_base) return;
    const uint64_t lo = std::max(a, g_base), hi = std::min(a + n, end);
    materialize_pages((lo - g_base) / kPage, (hi - g_base + kPage - 1) / kPage);
}

}  // namespace nxrt::mem::lazy
