// SPDX-License-Identifier: GPL-3.0-or-later
// Semantics adapted from SuperMarioWonderRecomp runtime/src/kernel.cpp and svc_process.cpp (MIT, Copyright (c) 2026 BelmanteGu); see THIRD_PARTY_NOTICES.md.
// Memory SVC group (include/nxrt/svc.h): heap, MapMemory/UnmapMemory, QueryMemory, permission and attribute calls, shared,
// transfer and physical memory views in the alias region. The address space and the Horizon vm map are in include/nxrt/memory.h.
#include <windows.h>

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "nxrt/game.h"
#include "nxrt/ftrace.h"
#include "nxrt/abi.h"
#include "nxrt/config.h"
#include "nxrt/gauge.h"
#include "nxrt/kernel.h"
#include "nxrt/log.h"
#include "nxrt/memory.h"
#include "nxrt/module.h"
#include "nxrt/svc.h"
#include "svc_call.h"

namespace nxrt {
namespace {

using kernel::kInvalidMemoryState;
using kernel::kOk;
using kernel::kOutOfMemory;
using svc_call::Answer;
using svc_call::Log;

constexpr const char* kTag = "svc";
constexpr uint64_t kPageMask = mem::kPage - 1;
constexpr uint32_t kPermR = 1, kPermW = 2, kPermRW = 3, kPermX = 4;
constexpr uint64_t kHeapStep = 2ull << 20;                 // SetHeapSize counts in 2 MiB
constexpr uint64_t kSwitch1HeapLimit = 4ull << 30;
constexpr uint64_t kReservedMemory = 64ull << 20;          // the same figure as in GetInfo's used memory (svc_info.cpp)
constexpr uint64_t kLowestView = 0x8000000;
constexpr uint32_t kAttrUncached = 0x08, kAttrPermissionLocked = 0x10;

unsigned long long U(uint64_t v) { return v; }

// A stretch of the game's address space. It may wrap round when it comes from the game: `within` and `walk` say no to that.
struct Range {
    uint64_t addr = 0, size = 0;
    uint64_t end() const { return addr + size; }
    void* host() const { return reinterpret_cast<void*>(static_cast<uintptr_t>(addr)); }
    bool within(Range o) const { return addr >= o.addr && size <= o.size && addr - o.addr <= o.size - size; }
    bool overlaps(Range o) const { return addr < o.end() && o.addr < end(); }
    Range common(Range o) const {                          // of two that overlap
        const uint64_t lo = std::max(addr, o.addr);
        return {lo, std::min(end(), o.end()) - lo};
    }
    uint32_t shape_error() const {                         // what the console says about the numbers alone; kOk: whole pages, not empty
        if (addr & kPageMask) return kernel::kInvalidAddress;
        return size == 0 || (size & kPageMask) ? kernel::kInvalidSize : kOk;
    }
};
constexpr Range kStackRegion{mem::kStackBase, mem::kStackSize};
constexpr Range kLowViews{kLowestView, mem::kMainBase - kLowestView}, kAliasRegion{mem::kAliasBase, mem::kAliasSize};

struct Block {                                             // of the memory map, or the part of one inside a range
    Range at;
    uint32_t state, perm;
};

std::mutex g_mu;                                           // all state of this file; a call holds it from its checks to its last change
Range g_heap{mem::kHeapBase, 0};
std::vector<Range> g_locked;                               // permission-locked parts of modules, a few per module, for the whole run

// MapMemory's bookkeeping: the source is inaccessible while the entry lives, `before` is what it was.
struct StackMap {
    uint64_t source = 0, size = 0;
    std::vector<Block> before;
};
std::map<uint64_t, StackMap> g_maps;                       // by destination

// Shows `visit` every block of the memory map that r touches, cut to r, in order. False when r wraps round or a visit says false.
template <class Visit>
bool walk(Range r, Visit visit) {
    if (r.end() < r.addr) return false;
    for (uint64_t a = r.addr; a < r.end();) {
        const mem::MapBlock b = mem::map_at(a);
        const Block part{r.common({b.addr, b.size}), b.state, b.perm};
        if (!visit(part)) return false;
        a = part.at.end();
    }
    return true;
}
bool all_free(Range r) {
    return walk(r, [](const Block& b) { return b.state == mem::MapState::Free; });
}
bool all_module_data(Range r) {
    return walk(r, [](const Block& b) { return b.state == mem::MapState::CodeData || b.state == mem::MapState::AliasCodeData; });
}
bool touches_locked(Range r) {
    return std::any_of(g_locked.begin(), g_locked.end(), [r](Range l) { return l.overlaps(r); });
}

// Gives committed pages a permission on the host and records it with the state.
bool recast(const Block& b) {
    const mem::Prot p = b.perm & kPermX ? (b.perm & kPermW ? mem::Prot::RWX : mem::Prot::RX)
                        : b.perm & kPermW ? mem::Prot::RW : b.perm & kPermR ? mem::Prot::R : mem::Prot::None;
    if (!mem::protect(b.at.addr, b.at.size, p)) return false;
    mem::map_record(b.at.addr, b.at.size, b.state, b.perm);
    return true;
}

// For the physical memory part: its range test and its refusals. The other calls leave the log line to their table entry.
bool in_map_region(uint64_t addr, uint64_t size) {
    const Range r{addr, size};
    return r.within(kLowViews) || r.within(kAliasRegion);
}
void fail(::Ctx* c, const char* what, uint32_t result, uint64_t a, uint64_t b, uint64_t d) {
    NXLOG_W(kTag, "%s refused with 0x%x: %llx %llx %llx", what, result, U(a), U(b), U(d));
    svc_ret(c, result);
}

// Windows refused the heap commit for lack of commit (ERROR_COMMITMENT_LIMIT: RAM plus page file used up; most often the page file is
// off or small). The heap is committed whole when the game sizes it (the game: 10.4 GiB at start-up), so this happens at boot, and the
// game would only crash on the first heap write (code 4). Say why in a box (not in a headless run or a test) and end with code 6.
[[noreturn]] void out_of_commit(uint64_t want) {
    char msg[768];
    std::snprintf(msg, sizeof msg,
                  "%s could not reserve %.1f GB of memory for the game: Windows' memory limit (RAM plus page file) is used up.\n\n"
                  "Turn on the page file: Settings > System > About > Advanced system settings > Performance Settings > Advanced > "
                  "Virtual memory > Change, tick \"Automatically manage paging file size for all drives\", then restart Windows. "
                  "Closing other programs can also help.",
                  game::info().title, static_cast<double>(want) / (1024.0 * 1024.0 * 1024.0));
    NXLOG_E(kTag, "%s", msg);
    log_flush();
    const std::string gfx = config_get_str("boot", "gfx", "");
    const bool quiet = gfx == "headless" || gfx == "null" || config_get_bool("gfx", "headless", false) ||
                       config_get_bool("gfx", "hidden", false);
    if (!quiet) MessageBoxA(nullptr, msg, game::info().title, MB_OK | MB_ICONERROR);
    TerminateProcess(GetCurrentProcess(), 6);
    for (;;) Sleep(1000);
}

Answer<1> size_heap(uint64_t size) {
    if (size % kHeapStep) return kernel::kInvalidSize;
    if (size > mem::kHeapMax || (size > kSwitch1HeapLimit && game::info().platform != game::Platform::Switch2)) return kOutOfMemory;
    uint64_t rest = kReservedMemory;
    for (const Module* m : modules()) rest += m->size();
    const uint64_t told = svc_total_memory();
    if (size + rest > told) return kOutOfMemory;

    std::unique_lock lk(g_mu);
    if (!mem::heap_exists()) {                             // the first call, or the address space was shut down since
        g_heap.size = 0;
        if (!mem::heap_create(0)) return kOutOfMemory;
    }
    const uint64_t old = g_heap.size;
    if (size > old) {
        if (!mem::heap_commit(old, size - old)) {
            if (mem::heap_commit_error() != ERROR_COMMITMENT_LIMIT) return kOutOfMemory;
            lk.unlock();                                   // the message box may stay for long: the diagnostics must not wait behind it
            out_of_commit(size - old);
        }
        mem::map_record(mem::kHeapBase + old, size - old, mem::MapState::Heap, kPermRW);
    } else if (size < old) {
        if (!mem::heap_decommit(size, old - size)) return kInvalidMemoryState;
        mem::map_record(mem::kHeapBase + size, old - size, mem::MapState::Free, 0);
    }
    g_heap.size = size;
    NXLOG_I(kTag, "the game's heap: %llu MiB, before %llu MiB, told memory %llu MiB", U(size >> 20), U(old >> 20), U(told >> 20));
    return {kOk, mem::kHeapBase};
}

uint32_t change_permission(uint64_t addr, uint64_t size, uint32_t perm) {
    const Range r{addr, size};
    if (const uint32_t e = r.shape_error()) return e;
    if (perm != 0 && perm != kPermR && perm != kPermRW) return kernel::kInvalidPermission;
    std::lock_guard lk(g_mu);
    if (!r.within(g_heap) && !r.within(kStackRegion) && !all_module_data(r)) return kInvalidMemoryState;
    // is_mapped is also false for pages without access, so permission 0 cannot be taken back with this call
    if (touches_locked(r) || !mem::is_mapped(addr, size)) return kInvalidMemoryState;
    return recast({r, mem::map_at(addr).state, perm}) ? kOk : kInvalidMemoryState;
}

uint32_t change_attribute(uint64_t addr, uint64_t size, uint32_t mask, uint32_t value) {
    const Range r{addr, size};
    if (const uint32_t e = r.shape_error()) return e;
    const bool lock = mask & kAttrPermissionLocked;
    // value within mask makes the unknown bits of both visible in mask; a lock can be set and never cleared
    if ((value & ~mask) || (mask & ~(kAttrUncached | kAttrPermissionLocked)) || (lock && !(value & kAttrPermissionLocked)))
        return kernel::kInvalidCombination;
    if (r.end() < addr) return kInvalidMemoryState;
    if (!lock) return kOk;                                 // Uncached means nothing on a coherent host
    std::lock_guard lk(g_mu);
    if (!all_module_data(r) || touches_locked(r)) return kInvalidMemoryState;
    g_locked.push_back(r);
    return kOk;
}

// ---- stack mappings: a copy, since only one side is accessible at a time and nobody can tell it from shared pages ----------------------

// The blocks of a source outside the heap must be one block of a module's data. The memory map keeps neighbours apart that differ in
// nothing (what an earlier map and unmap leave behind), so equal neighbours count as one.
bool one_data_block(const std::vector<Block>& blocks) {
    return std::all_of(blocks.begin(), blocks.end(), [&](const Block& b) { return b.state == mem::MapState::CodeData && b.perm == blocks[0].perm; });
}

// Source pages, read-write on the host now, become what they were before the map.
void restore(const std::vector<Block>& before, Range source) {
    for (const Block& b : before) {
        if (!b.at.overlaps(source)) continue;
        const Block part{b.at.common(source), b.state, b.perm};
        if (b.perm == kPermRW) mem::map_record(part.at.addr, part.at.size, part.state, part.perm);
        else recast(part);
    }
}

uint32_t map_stack(uint64_t to, uint64_t from, uint64_t size) {
    const Range stack{to, size}, source{from, size};
    if (from & kPageMask) return kernel::kInvalidAddress;
    if (const uint32_t e = stack.shape_error()) return e;
    NXFT_MIN("MapMemory.pages", 1000000);
    std::lock_guard lk(g_mu);
    if (!stack.within(kStackRegion) || !all_free(stack)) return kInvalidMemoryState;
    StackMap m{from, size, {}};
    const bool known = walk(source, [&m](const Block& b) {
        m.before.push_back(b);
        return b.state != mem::MapState::Free;
    });
    if (!known || !mem::is_mapped(from, size)) return kInvalidMemoryState;
    if (!source.within(g_heap) && !one_data_block(m.before)) return kInvalidMemoryState;
    if (!mem::commit(to, size)) return kOutOfMemory;
    std::memcpy(stack.host(), source.host(), size);
    for (const Block& b : m.before) {
        if (recast({b.at, b.state, 0})) continue;
        mem::protect(from, size, mem::Prot::RW);
        restore(m.before, source);
        mem::decommit(to, size);
        return kInvalidMemoryState;
    }
    mem::map_record(to, size, mem::MapState::Stack, kPermRW);
    g_maps.insert_or_assign(to, std::move(m));
    return kOk;
}

uint32_t unmap_stack(uint64_t to, uint64_t from, uint64_t size) {
    const Range stack{to, size}, source{from, size};
    if (from & kPageMask) return kernel::kInvalidAddress;
    if (const uint32_t e = stack.shape_error()) return e;
    std::lock_guard lk(g_mu);
    auto it = g_maps.upper_bound(to);
    if (it == g_maps.begin()) return kInvalidMemoryState;
    StackMap& m = (--it)->second;
    const Range whole{it->first, m.size};
    const uint64_t skipped = to - whole.addr;
    const bool from_start = skipped == 0, to_end = stack.end() == whole.end();
    if (!stack.within(whole) || from != m.source + skipped || !(from_start || to_end)) return kInvalidMemoryState;
    // The game may have closed a part of the stack (a guard page), and the copy back has to read it.
    if (!mem::is_mapped(to, size) && !mem::protect(to, size, mem::Prot::R)) return kInvalidMemoryState;
    if (!mem::protect(from, size, mem::Prot::RW)) return kInvalidMemoryState;
    std::memcpy(source.host(), stack.host(), size);
    restore(m.before, source);
    mem::decommit(to, size);
    mem::map_record(to, size, mem::MapState::Free, 0);
    if (from_start && !to_end) {                           // the rest stays under its new first address
        StackMap rest{from + size, whole.size - size, std::move(m.before)};
        g_maps.erase(it);
        g_maps.emplace(stack.end(), std::move(rest));
    } else if (from_start) {
        g_maps.erase(it);
    } else {
        m.size = skipped;
    }
    return kOk;
}

struct MemoryInfo {                                        // as the console writes it (switchbrew "SVC", MemoryInfo)
    uint64_t base, size;
    uint32_t type, attribute, permission, ipc_count, device_count, zero;
};
static_assert(sizeof(MemoryInfo) == 0x28);

Answer<1> query(uint64_t out, uint64_t, uint64_t addr) {
    if (!out) return kernel::kInvalidAddress;
    MemoryInfo info{};
    {
        std::lock_guard lk(g_mu);
        const mem::MapBlock b = mem::map_at(addr);
        const bool locked = b.state != mem::MapState::Free && touches_locked({b.addr, b.size});
        info = {b.addr, b.size, b.state, locked ? kAttrPermissionLocked : 0, b.perm, 0, 0, 0};
    }
    std::memcpy(Range{out}.host(), &info, sizeof info);
    return {kOk, 0};
}

// ---- MapPhysicalMemory (0x2C) / UnmapPhysicalMemory (0x2D) -------------------------------------------------------------------
// Page granular, as on the console (mesosphere KPageTable::MapPhysicalMemory / UnmapPhysicalMemory): map backs only the pages of the
// range that are not mapped yet (a fully mapped range succeeds), unmap releases only the mapped pages; every other page of the range must
// be free. nn::os's virtual address memory manager (VAMM) depends on it: it maps and unmaps sub-ranges of the regions it reserved.
// Host side: one reservation per 64 KiB granule, its mapped pages in a 16-bit mask; pages are committed and decommitted individually
// (fresh pages read as zero, like the kernel's cleared pages) and the granule is released when its last page goes.
std::map<uint64_t, uint16_t> g_phys;   // granule base -> mask of the physical pages mapped in it (bit n = page n of the granule)
constexpr uint64_t kGranule = mem::kAllocGranularity;
constexpr uint64_t kGranulePages = kGranule / mem::kPage;
static_assert(kGranulePages == 16, "the page mask of a granule is 16 bits");

uint16_t page_bits(uint64_t g, uint64_t lo, uint64_t hi) {   // the pages of granule g inside [lo, hi)
    const uint64_t a = lo > g ? lo : g, e = hi < g + kGranule ? hi : g + kGranule;
    if (a >= e) return 0;
    const uint64_t first = (a - g) / mem::kPage, n = (e - a) / mem::kPage;
    return static_cast<uint16_t>(((1u << n) - 1u) << first);
}
bool granule_free(uint64_t g) {   // nothing of the host's (or another window's) in the granule
    MEMORY_BASIC_INFORMATION mi{};
    if (!VirtualQuery(reinterpret_cast<void*>(g), &mi, sizeof mi)) return false;
    return mi.State == MEM_FREE && reinterpret_cast<uint64_t>(mi.BaseAddress) + mi.RegionSize >= g + kGranule;
}
GaugeHook gauge_physical_bytes("mem.physical_bytes", [] {   // MapPhysicalMemory pages mapped now
    std::lock_guard lk(g_mu);
    uint64_t n = 0;
    for (const auto& kv : g_phys) n += static_cast<uint64_t>(std::popcount(kv.second)) * mem::kPage;
    return static_cast<int64_t>(n);
});

void map_physical_memory(::Ctx* c) {
    const uint64_t addr = reg(c, 0), size = reg(c, 1);
    if (addr & kPageMask) {
        fail(c, "MapPhysicalMemory", kernel::kInvalidAddress, addr, size, 0);
        return;
    }
    if (size == 0 || (size & kPageMask)) {
        fail(c, "MapPhysicalMemory", kernel::kInvalidSize, addr, size, 0);
        return;
    }
    std::lock_guard lk(g_mu);
    const uint64_t end = addr + size;
    if (end < addr || !in_map_region(addr, size)) {
        fail(c, "MapPhysicalMemory (outside the map region)", kernel::kInvalidMemoryState, addr, size, 0);
        return;
    }
    // check first (nothing changes on a refusal): each page is mapped physical memory already, or free
    for (uint64_t g = addr & ~(kGranule - 1); g < end; g += kGranule) {
        const uint16_t want = page_bits(g, addr, end);
        auto it = g_phys.find(g);
        const uint16_t add = static_cast<uint16_t>(want & ~(it == g_phys.end() ? 0 : it->second));
        if (!add) continue;
        bool ok = it != g_phys.end() || granule_free(g);
        for (uint64_t i = 0; ok && i < kGranulePages; ++i)
            if ((add & (1u << i)) && mem::map_at(g + i * mem::kPage).state != mem::MapState::Free) ok = false;
        if (!ok) {
            fail(c, "MapPhysicalMemory (range holds other memory)", kernel::kInvalidMemoryState, addr, size, 0);
            return;
        }
    }
    for (uint64_t g = addr & ~(kGranule - 1); g < end; g += kGranule) {
        const uint16_t want = page_bits(g, addr, end);
        auto it = g_phys.find(g);
        if (it == g_phys.end()) {
            if (VirtualAlloc(reinterpret_cast<void*>(g), static_cast<SIZE_T>(kGranule), MEM_RESERVE, PAGE_READWRITE) != reinterpret_cast<void*>(g)) {
                NXLOG_E(kTag, "MapPhysicalMemory: reserving %llx failed, error %lu", U(g), static_cast<unsigned long>(GetLastError()));
                svc_ret(c, kernel::kOutOfMemory);
                return;
            }
            it = g_phys.emplace(g, uint16_t{0}).first;
        }
        const uint16_t add = static_cast<uint16_t>(want & ~it->second);
        for (uint64_t i = 0; i < kGranulePages; ++i) {
            if (!(add & (1u << i))) continue;
            uint64_t n = 1;   // a run of pages committed at once
            while (i + n < kGranulePages && (add & (1u << (i + n)))) ++n;
            const uint64_t a = g + i * mem::kPage;
            if (!VirtualAlloc(reinterpret_cast<void*>(a), static_cast<SIZE_T>(n * mem::kPage), MEM_COMMIT, PAGE_READWRITE)) {
                NXLOG_E(kTag, "MapPhysicalMemory: committing %llx failed, error %lu", U(a), static_cast<unsigned long>(GetLastError()));
                svc_ret(c, kernel::kOutOfMemory);
                return;
            }
            mem::map_record(a, n * mem::kPage, mem::MapState::Alias, kPermRW);
            i += n - 1;
        }
        it->second = static_cast<uint16_t>(it->second | add);
    }
    NXLOG_D(kTag, "MapPhysicalMemory(addr %llx, size %llx)", U(addr), U(size));
    svc_ret(c, kernel::kOk);
}

void unmap_physical_memory(::Ctx* c) {
    const uint64_t addr = reg(c, 0), size = reg(c, 1);
    if (addr & kPageMask) {
        fail(c, "UnmapPhysicalMemory", kernel::kInvalidAddress, addr, size, 0);
        return;
    }
    if (size == 0 || (size & kPageMask)) {
        fail(c, "UnmapPhysicalMemory", kernel::kInvalidSize, addr, size, 0);
        return;
    }
    std::lock_guard lk(g_mu);
    const uint64_t end = addr + size;
    if (end < addr || !in_map_region(addr, size)) {
        fail(c, "UnmapPhysicalMemory (outside the map region)", kernel::kInvalidMemoryState, addr, size, 0);
        return;
    }
    // check first: each page of the range is mapped physical memory or free
    for (uint64_t g = addr & ~(kGranule - 1); g < end; g += kGranule) {
        auto it = g_phys.find(g);
        const uint16_t other = static_cast<uint16_t>(page_bits(g, addr, end) & ~(it == g_phys.end() ? 0 : it->second));
        for (uint64_t i = 0; i < kGranulePages; ++i)
            if ((other & (1u << i)) && mem::map_at(g + i * mem::kPage).state != mem::MapState::Free) {
                fail(c, "UnmapPhysicalMemory (range holds other memory)", kernel::kInvalidMemoryState, addr, size, 0);
                return;
            }
    }
    for (uint64_t g = addr & ~(kGranule - 1); g < end; g += kGranule) {
        auto it = g_phys.find(g);
        if (it == g_phys.end()) continue;
        const uint16_t drop = static_cast<uint16_t>(page_bits(g, addr, end) & it->second);
        if (!drop) continue;
        it->second = static_cast<uint16_t>(it->second & ~drop);
        if (it->second == 0) {
            VirtualFree(reinterpret_cast<void*>(g), 0, MEM_RELEASE);
            mem::map_record(g, kGranule, mem::MapState::Free, 0);   // the granule's other pages were free already
            g_phys.erase(it);
            continue;
        }
        for (uint64_t i = 0; i < kGranulePages; ++i)
            if (drop & (1u << i)) {
                VirtualFree(reinterpret_cast<void*>(g + i * mem::kPage), static_cast<SIZE_T>(mem::kPage), MEM_DECOMMIT);
                mem::map_record(g + i * mem::kPage, mem::kPage, mem::MapState::Free, 0);
            }
    }
    NXLOG_D(kTag, "UnmapPhysicalMemory(addr %llx, size %llx)", U(addr), U(size));
    svc_ret(c, kernel::kOk);
}

// ---- views of shared and transfer memory -------------------------------------------------------------------------------------------------
// A view is private memory at the address the game chose. Its bytes come from the object's home when it is opened and go back when it is
// closed. The host reserves in 64 KiB steps and a view may start at any page, so views share the steps at their ends.
struct View {
    std::shared_ptr<kernel::KernelObject> object;
    uint64_t home = 0, size = 0;
};
std::map<uint64_t, View> g_views;                          // by address
std::map<uint64_t, uint32_t> g_view_steps;                 // reserved step -> views with pages in it

// Gives up the view's pages from its start up to `r.end()`; a step goes back to the host with its last view.
void drop_pages(Range r) {
    for (uint64_t a = r.addr; a < r.end();) {
        const uint64_t step = a & ~(kGranule - 1), next = std::min(step + kGranule, r.end());
        const auto it = g_view_steps.find(step);
        if (--it->second) {
            mem::decommit(a, next - a);
        } else {
            VirtualFree(Range{step}.host(), 0, MEM_RELEASE);
            g_view_steps.erase(it);
        }
        a = next;
    }
}

// Memory for a view: its own steps, or steps other views have. False, with nothing changed, when something of the host's is in the way.
bool take_pages(Range r) {
    for (uint64_t a = r.addr; a < r.end();) {
        const uint64_t step = a & ~(kGranule - 1), next = std::min(step + kGranule, r.end());
        void* const at = Range{step}.host();
        if (!g_view_steps.contains(step) && VirtualAlloc(at, static_cast<SIZE_T>(kGranule), MEM_RESERVE, PAGE_READWRITE) != at) {
            drop_pages({r.addr, a - r.addr});
            return false;
        }
        ++g_view_steps[step];
        if (!mem::commit(a, next - a)) {
            drop_pages({r.addr, next - r.addr});
            return false;
        }
        a = next;
    }
    return true;
}

// The two kinds of object a view can show: where its bytes live, whether it can be opened and closed now, and what it learns of a view.
struct SharedKind {
    using Object = kernel::SharedMemory;
    static constexpr uint32_t kState = mem::MapState::Shared;
    static uint64_t home(const Object& o) { return o.address(); }
    static bool usable(const Object&) { return true; }
    static bool shown_at(const Object& o, uint64_t addr) { return o.address() == addr; }
    static void moved(Object& o, uint64_t addr) { o.move_to(addr); }   // services write to address(): into the view while there is one
};
struct TransferKind {
    using Object = kernel::TransferMemory;
    static constexpr uint32_t kState = mem::MapState::Transfer;
    static uint64_t home(const Object& o) { return o.addr; }
    static bool usable(const Object& o) { return mem::is_mapped(o.addr, o.size); }
    static bool shown_at(const Object&, uint64_t) { return true; }
    static void moved(Object&, uint64_t) {}
};

template <class Kind>
uint32_t open_view(uint32_t handle, uint64_t addr, uint64_t size, uint32_t perm) {
    const auto object = kernel::object_as<typename Kind::Object>(handle);
    if (!object) return kernel::kInvalidHandle;
    const Range r{addr, size};
    if (const uint32_t e = r.shape_error()) return e;
    if (size > object->size) return kernel::kInvalidSize;
    std::lock_guard lk(g_mu);
    if (!Kind::usable(*object) || !in_map_region(addr, size) || !all_free(r) || !take_pages(r)) return kInvalidMemoryState;
    const View v{object, Kind::home(*object), size};
    std::memcpy(r.host(), Range{v.home}.host(), size);
    mem::map_record(addr, size, Kind::kState, perm);
    g_views.insert_or_assign(addr, v);
    Kind::moved(*object, addr);
    return kOk;
}

template <class Kind>
uint32_t close_view(uint32_t handle, uint64_t addr, uint64_t size) {
    const auto object = kernel::object_as<typename Kind::Object>(handle);
    if (!object) return kernel::kInvalidHandle;
    const Range r{addr, size};
    if (const uint32_t e = r.shape_error()) return e;
    std::lock_guard lk(g_mu);
    const auto it = g_views.find(addr);
    if (it == g_views.end() || it->second.object != object || it->second.size != size || !Kind::shown_at(*object, addr) || !Kind::usable(*object))
        return kInvalidMemoryState;
    const uint64_t home = it->second.home;
    std::memcpy(Range{home}.host(), r.host(), size);
    Kind::moved(*object, home);
    drop_pages(r);
    mem::map_record(addr, size, mem::MapState::Free, 0);
    g_views.erase(it);
    return kOk;
}

Answer<1> with_handle(std::shared_ptr<kernel::KernelObject> object) {
    const uint32_t handle = kernel::add_handle(std::move(object));
    if (!handle) return kernel::kOutOfResource;
    return {kOk, handle};
}

Answer<1> create_shared(uint64_t size, uint32_t, uint32_t) {   // the permissions are not enforced
    if (size == 0) return kernel::kInvalidSize;
    if (size > mem::kKernelSize) return kOutOfMemory;
    const uint64_t bytes = (size + kPageMask) & ~kPageMask;
    const uint64_t home = mem::alloc_kernel(bytes);        // fresh pages: zero
    if (!home) return kOutOfMemory;
    return with_handle(std::make_shared<kernel::SharedMemory>(home, bytes));
}

Answer<1> create_transfer(uint64_t addr, uint64_t size, uint32_t) {
    return with_handle(std::make_shared<kernel::TransferMemory>(addr, size));
}

// Cache flushes and SetGpuMemoryAttribute: the host's caches are coherent.
uint32_t nothing_to_do() { return kOk; }

template <uint32_t Number, auto Fn, int First = 0>
constexpr svc_call::Entry logged = svc_call::entry<Number, Fn, First, Log::Refusals>;

constexpr svc_call::Entry kMemoryCalls[] = {
    logged<0x01, size_heap, 1>,
    logged<0x02, change_permission>,
    logged<0x03, change_attribute>,
    logged<0x04, map_stack>,
    logged<0x05, unmap_stack>,
    logged<0x06, query>,
    logged<0x13, open_view<SharedKind>>,
    logged<0x14, close_view<SharedKind>>,
    logged<0x15, create_transfer, 1>,
    svc_call::entry<0x2A, nothing_to_do>,
    svc_call::entry<0x2B, nothing_to_do>,
    svc_call::entry<0x2C, map_physical_memory>,
    svc_call::entry<0x2D, unmap_physical_memory>,
    logged<0x50, create_shared, 1>,
    logged<0x51, open_view<TransferKind>>,
    logged<0x52, close_view<TransferKind>>,
    svc_call::entry<0x80, nothing_to_do>,
};

// ---- gauges (include/nxrt/gauge.h) ----
template <class Map>
int64_t count_of(const Map& m) {
    std::lock_guard lk(g_mu);
    return static_cast<int64_t>(m.size());
}
template <class Map>
int64_t bytes_of(const Map& m) {
    std::lock_guard lk(g_mu);
    uint64_t n = 0;
    for (const auto& [addr, what] : m) n += what.size;
    return static_cast<int64_t>(n);
}
GaugeHook gauge_heap_bytes("mem.heap_bytes", [] { return static_cast<int64_t>(svc_current_heap_size()); });
GaugeHook gauge_maps("mem.maps", [] { return count_of(g_maps); });                         // MapMemory mappings live
GaugeHook gauge_map_bytes("mem.map_bytes", [] { return bytes_of(g_maps); });
GaugeHook gauge_windows("mem.windows", [] { return count_of(g_views); });                  // shared and transfer memory views live
GaugeHook gauge_window_bytes("mem.window_bytes", [] { return bytes_of(g_views); });
GaugeHook gauge_reservations("mem.alias_reservations", [] { return count_of(g_view_steps); });   // 64 KiB host steps behind the views
}  // namespace

uint64_t svc_current_heap_size() {
    std::lock_guard lk(g_mu);
    return mem::heap_exists() ? g_heap.size : 0;           // 0 again after mem::shutdown
}

void svc_register_memory_group() { svc_call::install(kMemoryCalls); }

}  // namespace nxrt
