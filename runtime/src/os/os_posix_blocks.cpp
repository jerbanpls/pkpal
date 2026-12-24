// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
// os_posix_blocks.cpp: memory taken from blocks of zeros and idle blocks of the guest heap (os_posix_blocks.h).
#include "os_posix_blocks.h"

#if defined(__linux__)

#include <fcntl.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <memory>
#include <mutex>

#include "../mem/lz4_block.h"
#include "nx_os.h"
#include "os_posix_mem.h"

using namespace nxos;

namespace {

namespace lz4 = nxrt::mem::lz4;

constexpr uint64_t kUnit = 1024;                    // the store is handed out in these
constexpr uint64_t kPackedMax = 48 * 1024;          // a block that packs to more stays as it is
constexpr uint32_t kHidden = 1, kFirstRecord = 2;   // g_rec: 0 shown, 1 hidden, else the record's first unit + 2
// Every run of hidden blocks costs up to two mappings, and Linux allows a process about 65,000 of them.
constexpr uint32_t kMaxRuns = 12000;
constexpr uint32_t kMaxStrangers = 4000;            // blocks that can no longer join their neighbours' mapping (fill_by_move), up to two each
#ifndef MREMAP_DONTUNMAP
#define MREMAP_DONTUNMAP 4
#endif

uint8_t* at(uint64_t a) { return reinterpret_cast<uint8_t*>(a); }

uint64_t now_ns() {
    timespec t{};
    clock_gettime(CLOCK_MONOTONIC, &t);
    return static_cast<uint64_t>(t.tv_sec) * 1'000'000'000 + static_cast<uint64_t>(t.tv_nsec);
}

// The first 64 bytes zero, and every other equal to the one 64 before it.
bool all_zero(const uint8_t* p) {
    static const uint8_t zeros[64] = {};
    return std::memcmp(p, zeros, sizeof zeros) == 0 && std::memcmp(p, p + sizeof zeros, kNxosBlock - sizeof zeros) == 0;
}

// ---- hidden and packed blocks. Set up by open before g_open; g_rec is written under the region lock ----
std::atomic<bool> g_open{false};
uint64_t g_base = 0, g_count = 0;                     // blocks [0, g_count) from g_base
std::unique_ptr<std::atomic<uint32_t>[]> g_rec;
uint32_t g_runs = 0;                                  // runs of blocks that are not shown (region lock)
int g_mem = -1;                                       // /proc/self/mem; -1: contents go in by moving pages (fill_by_move)
uint32_t g_strangers = 0;                             // region lock
bool g_moves_own = true;                              // a block's own mapping can be moved aside; set by open
uint8_t* g_store = nullptr;
uint64_t g_units = 0;
std::unique_ptr<bool[]> g_used;                       // per unit (region lock; only the walker sets one)
uint64_t g_cursor = 0;                                // walker
alignas(64) uint8_t g_out[kNxosBlock];                // unpacking (region lock)
alignas(64) uint8_t g_in[kNxosBlock], g_small[kPackedMax + 4];   // packing (walker)
uint16_t g_table[lz4::kTable];
std::atomic<uint64_t> g_packed{0}, g_units_used{0}, g_back_hidden{0}, g_back_packed{0}, g_ns{0}, g_ns_max{0};

uint64_t block_at(uint64_t i) { return g_base + i * kNxosBlock; }
bool in_range(uint64_t p) { return g_open.load(std::memory_order_acquire) && p >= g_base && p < g_base + g_count * kNxosBlock; }
bool gone(uint64_t i) { return i < g_count && g_rec[i].load(std::memory_order_relaxed) != 0; }
uint64_t units_of(uint32_t packed) { return (packed + 4 + kUnit - 1) / kUnit; }
uint32_t record_size(const uint8_t* r) { uint32_t n; std::memcpy(&n, r, 4); return n; }

// ---- the contents of a block without access ----
// Without /proc/self/mem. The block's own mapping moves aside (an empty one stays, so the address is never free), is filled and moves
// back over it, still without access. Its own and not a new one: Linux joins a mapping that held memory with its neighbours only where it
// was made, so new ones would leave one mapping more for every block that ever came back. A new one is for a system or a block that cannot
// be moved that way (several mappings in one block); those are counted.
bool fill_by_move(uint64_t a, const uint8_t* from) {
    void* p = ::mremap(at(a), kNxosBlock, kNxosBlock, MREMAP_MAYMOVE | MREMAP_DONTUNMAP);
    const bool stranger = p == MAP_FAILED;
    if (stranger) {
        p = ::mmap(nullptr, kNxosBlock, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
        if (p == MAP_FAILED) return false;
        ::madvise(p, kNxosBlock, MADV_NOHUGEPAGE);   // as the heap
    }
    if (::mprotect(p, kNxosBlock, PROT_READ | PROT_WRITE) == 0) {
        std::memcpy(p, from, kNxosBlock);
        if (::mprotect(p, kNxosBlock, PROT_NONE) == 0 && ::mremap(p, kNxosBlock, kNxosBlock, MREMAP_MAYMOVE | MREMAP_FIXED, at(a)) == at(a)) {
            g_strangers += stranger ? 1 : 0;
            return true;
        }
    }
    ::munmap(p, kNxosBlock);
    // A move that failed half way may have left the address free: nobody else may get it.
    ::mmap(at(a), kNxosBlock, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED_NOREPLACE, -1, 0);
    return false;
}

bool fill(uint64_t a, const uint8_t* from) {
    if (g_mem < 0) return fill_by_move(a, from);
    for (uint64_t done = 0; done < kNxosBlock;) {
        const ssize_t k = ::pwrite(g_mem, from + done, kNxosBlock - done, static_cast<off_t>(a + done));
        if (k <= 0) return false;
        done += static_cast<uint64_t>(k);
    }
    return true;
}

// Without /proc/self/mem the block is readable for the copy: under the region lock, so it cannot be freed meanwhile and a write waits.
bool copy_out(uint64_t a, uint8_t* to) {
    if (g_mem >= 0) return ::pread(g_mem, to, kNxosBlock, static_cast<off_t>(a)) == static_cast<ssize_t>(kNxosBlock);
    if (::mprotect(at(a), kNxosBlock, PROT_READ) != 0) return false;
    std::memcpy(to, at(a), kNxosBlock);
    return ::mprotect(at(a), kNxosBlock, PROT_NONE) == 0;
}

// ---- under the region lock ----
void store_free(uint64_t first, uint64_t n) {
    const uint64_t page_units = static_cast<uint64_t>(sysconf(_SC_PAGESIZE)) / kUnit;
    std::fill(&g_used[first], &g_used[first] + n, false);
    g_units_used.fetch_sub(n, std::memory_order_relaxed);
    for (uint64_t p = first / page_units; p <= (first + n - 1) / page_units; ++p) {   // pages that hold nothing any more
        const bool* const u = &g_used[p * page_units];
        if (std::find(u, u + page_units, true) == u + page_units) ::madvise(g_store + p * page_units * kUnit, page_units * kUnit, MADV_DONTNEED);
    }
}

void mark_shown(uint64_t i) {
    g_rec[i].store(0, std::memory_order_release);
    g_runs = g_runs + (i && gone(i - 1) ? 1 : 0) + (gone(i + 1) ? 1 : 0) - 1;
}

// The contents are in place before the block is accessible. False: it stays as it is, and the access that asked ends in the crash report.
bool show(uint64_t i) {
    const uint32_t rec = g_rec[i].load(std::memory_order_relaxed);
    if (!rec) return true;
    const uint64_t a = block_at(i);
    if (rec == kHidden) {
        if (!region_apply(a, kNxosBlock)) return false;
        mark_shown(i);
        g_back_hidden.fetch_add(1, std::memory_order_relaxed);
        return true;
    }
    const uint64_t t0 = now_ns();
    const uint8_t* const r = g_store + (rec - kFirstRecord) * kUnit;
    const uint32_t n = record_size(r);
    if (lz4::unpack(r + 4, n, g_out, sizeof g_out) != static_cast<long>(sizeof g_out)) return false;
    if (!fill(a, g_out) || !region_apply(a, kNxosBlock)) return false;
    store_free(rec - kFirstRecord, units_of(n));
    mark_shown(i);
    g_packed.fetch_sub(1, std::memory_order_relaxed);
    g_back_packed.fetch_add(1, std::memory_order_relaxed);
    const uint64_t ns = now_ns() - t0;
    g_ns.fetch_add(ns, std::memory_order_relaxed);
    if (ns > g_ns_max.load(std::memory_order_relaxed)) g_ns_max.store(ns, std::memory_order_relaxed);
    return true;
}

// ---- the walker ----
// The first unit of a free run of n, or g_units. Without the lock: others only free units meanwhile.
uint64_t store_find(uint64_t n) {
    for (uint64_t seen = 0, run = 0, u = g_cursor; seen < g_units + n; ++seen, ++u) {
        if (u >= g_units) u = run = 0;
        run = g_used[u] ? 0 : run + 1;
        if (run == n) return u + 1 - n;
    }
    return g_units;
}

// Can this system fill and read a block that nobody may access, and does the block then hold it?
bool self_test() {
    uint8_t* const p = static_cast<uint8_t*>(::mmap(nullptr, kNxosBlock, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
    if (p == MAP_FAILED) return false;
    for (uint64_t k = 0; k < kNxosBlock; ++k) g_in[k] = static_cast<uint8_t>(k * 7 + (k >> 8));
    const uint64_t a = reinterpret_cast<uintptr_t>(p);
    std::memset(g_out, 0, sizeof g_out);
    const bool ok = fill(a, g_in) && copy_out(a, g_out) && std::memcmp(g_in, g_out, kNxosBlock) == 0 &&
                    ::mprotect(p, kNxosBlock, PROT_READ) == 0 && std::memcmp(g_in, p, kNxosBlock) == 0;
    ::munmap(p, kNxosBlock);
    return ok;
}

}  // namespace

NxosBlock nxos_zero_block(uint64_t block, bool give, NxosInUse in_use) {
    std::lock_guard<std::mutex> guard(region_mutex());
    if ((in_range(block) && gone((block - g_base) / kNxosBlock)) || !region_plain(block, kNxosBlock) || in_use(block, block + kNxosBlock)) return NxosBlock::Busy;
    if (!all_zero(at(block))) return NxosBlock::NotZero;
    if (!give) return NxosBlock::Zero;
    NxosBlock result = NxosBlock::Failed;
    if (::mprotect(at(block), kNxosBlock, PROT_READ) == 0) {
        if (!all_zero(at(block))) result = NxosBlock::NotZero;   // written since the first look
        else if (::madvise(at(block), kNxosBlock, MADV_DONTNEED) == 0) result = NxosBlock::Done;
    }
    return region_apply(block, kNxosBlock) ? result : NxosBlock::Failed;
}

const char* nxos_blocks_open(uint64_t base, uint64_t size, uint64_t store) {
    if (g_open.load()) return "already open";
    if (g_mem < 0) g_mem = ::open("/proc/self/mem", O_RDWR | O_CLOEXEC);
    g_strangers = 0;
    if (g_mem < 0 || !self_test()) {   // Android refuses the file to an app
        if (g_mem >= 0) ::close(g_mem);
        g_mem = -1;
        if (!self_test()) return "the system fills a block without access neither through /proc/self/mem nor by moving pages";
    }
    if (!g_store) {
        void* const p = ::mmap(nullptr, store, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
        if (p == MAP_FAILED) return "no address range for the store";
        ::madvise(p, store, MADV_NOHUGEPAGE);
        g_store = static_cast<uint8_t*>(p);
        g_units = store / kUnit;
        g_used.reset(new bool[g_units]());
    }
    g_base = base;
    g_count = size / kNxosBlock;
    g_rec.reset(new std::atomic<uint32_t>[g_count]());
    g_moves_own = g_strangers == 0;   // the self-test counted
    g_runs = g_strangers = 0;
    g_open.store(true, std::memory_order_release);
    return nullptr;
}

const char* nxos_blocks_way() { return g_mem >= 0 ? "through /proc/self/mem" : "by moving pages"; }

void nxos_blocks_close() {   // the arrays stay: a late fault may still look
    if (g_open.load()) nxos_blocks_fence(g_base, g_count * kNxosBlock);
}

NxosBlock nxos_block_hide(uint64_t block, NxosInUse in_use) {
    std::lock_guard<std::mutex> guard(region_mutex());
    const uint64_t i = (block - g_base) / kNxosBlock;
    if (gone(i) || !region_plain(block, kNxosBlock) || in_use(block, block + kNxosBlock)) return NxosBlock::Busy;
    // Where no mapping can be moved aside, every packed block becomes a stranger when it comes back.
    const uint64_t strangers = g_strangers + (g_moves_own ? 0 : g_packed.load(std::memory_order_relaxed));
    if (g_runs >= kMaxRuns || strangers >= kMaxStrangers) return NxosBlock::Full;
    if (::mprotect(at(block), kNxosBlock, PROT_NONE) != 0) {
        region_apply(block, kNxosBlock);
        return NxosBlock::Failed;
    }
    g_runs = g_runs + 1 - (i && gone(i - 1) ? 1 : 0) - (gone(i + 1) ? 1 : 0);
    g_rec[i].store(kHidden, std::memory_order_release);
    return NxosBlock::Done;
}

NxosBlock nxos_block_pack(uint64_t block) {
    const uint64_t i = (block - g_base) / kNxosBlock;
    // Only this thread hides blocks: one that is still hidden at the end was not touched since, and the copy is what it holds.
    if (g_rec[i].load(std::memory_order_acquire) != kHidden) return NxosBlock::Busy;
    bool read = false;
    if (g_mem >= 0) {
        read = copy_out(block, g_in);
    } else {
        std::lock_guard<std::mutex> guard(region_mutex());
        if (g_rec[i].load(std::memory_order_relaxed) != kHidden) return NxosBlock::Busy;
        read = copy_out(block, g_in);
    }
    const uint32_t n = read ? static_cast<uint32_t>(lz4::pack(g_in, kNxosBlock, g_small + 4, kPackedMax, g_table)) : 0;
    std::memcpy(g_small, &n, 4);
    const uint64_t units = units_of(n), first = n ? store_find(units) : g_units;

    std::lock_guard<std::mutex> guard(region_mutex());
    if (g_rec[i].load(std::memory_order_relaxed) != kHidden) return NxosBlock::Busy;
    if (first == g_units) {
        show(i);
        return !read ? NxosBlock::Failed : n ? NxosBlock::Full : NxosBlock::Incompressible;
    }
    std::fill(&g_used[first], &g_used[first] + units, true);
    g_units_used.fetch_add(units, std::memory_order_relaxed);
    std::memcpy(g_store + first * kUnit, g_small, n + 4);
    if (::madvise(at(block), kNxosBlock, MADV_DONTNEED) != 0) {
        store_free(first, units);
        show(i);
        return NxosBlock::Failed;
    }
    g_cursor = first + units;
    g_rec[i].store(static_cast<uint32_t>(first) + kFirstRecord, std::memory_order_release);
    g_packed.fetch_add(1, std::memory_order_relaxed);
    return NxosBlock::Done;
}

NxosBlockState nxos_block_state(uint64_t block) {
    if (!in_range(block)) return NxosBlockState::Shown;
    const uint32_t r = g_rec[(block - g_base) / kNxosBlock].load(std::memory_order_acquire);
    return !r ? NxosBlockState::Shown : r == kHidden ? NxosBlockState::Hidden : NxosBlockState::Packed;
}

NxosBlockStats nxos_block_stats() {
    NxosBlockStats s;
    s.packed = g_packed.load(std::memory_order_relaxed);
    s.store_bytes = g_units_used.load(std::memory_order_relaxed) * kUnit;
    s.shown_hidden = g_back_hidden.load(std::memory_order_relaxed);
    s.shown_packed = g_back_packed.load(std::memory_order_relaxed);
    s.unpack_ns = g_ns.load(std::memory_order_relaxed);
    s.unpack_ns_max = g_ns_max.load(std::memory_order_relaxed);
    return s;
}
void nxos_block_stats_reset_max() { g_ns_max.store(0, std::memory_order_relaxed); }

bool nxos_blocks_settle(uint64_t p, uint64_t access) {
    std::lock_guard<std::mutex> guard(region_mutex());
    if (in_range(p) && gone((p - g_base) / kNxosBlock)) return show((p - g_base) / kNxosBlock);
    return region_writable(p) || (access == kFaultAccessRead && region_plain(p, 1));
}

void nxos_blocks_fence(uint64_t p, uint64_t size) {
    std::lock_guard<std::mutex> guard(region_mutex());
    nxos_blocks_show(p, size);
}

void nxos_blocks_show(uint64_t p, uint64_t size) {
    if (!g_open.load(std::memory_order_acquire) || !size) return;
    const uint64_t end = g_base + g_count * kNxosBlock;
    if (p >= end || p + size <= g_base) return;
    const uint64_t first = (std::max(p, g_base) - g_base) / kNxosBlock, last = (std::min(p + size, end) - 1 - g_base) / kNxosBlock;
    for (uint64_t i = first; i <= last; ++i)
        if (gone(i)) show(i);
}

#elif !defined(_WIN32)

void nxos_blocks_show(uint64_t, uint64_t) {}   // no block is ever taken (giveback.cpp)

#endif
