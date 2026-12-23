// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
// The console's memory map, as svcQueryMemory reports it (contract: include/nxrt/memory.h). A record beside the real mappings: nothing here
// touches memory.
#include "memory_map.h"

#include "nxrt/gauge.h"
#include "nxrt/memory.h"

#include <iterator>
#include <map>
#include <mutex>

namespace nxrt::mem {
namespace {

constexpr uint64_t kVmEnd = 0x8000000000ull;   // end of the address space reported by map_at (39 bits)

struct Extent {
    uint64_t end;
    uint32_t state, perm;
};
std::mutex g_map_mu;
std::map<uint64_t, Extent> g_map;              // start -> block; no two overlap, free room has none (g_map_mu)

GaugeHook gauge_vm_blocks("mem.vm_blocks", [] {   // blocks kept for svcQueryMemory
    std::lock_guard lk(g_map_mu);
    return static_cast<int64_t>(g_map.size());
});

// Takes [start, end) out of every block; the parts outside stay. Returns the first block behind the hole. g_map_mu held.
std::map<uint64_t, Extent>::iterator cut_out(uint64_t start, uint64_t end) {
    auto it = g_map.lower_bound(start);
    if (it != g_map.begin()) {
        Extent& before = std::prev(it)->second;
        if (before.end > end) it = g_map.emplace_hint(it, end, before);
        if (before.end > start) before.end = start;
    }
    while (it != g_map.end() && it->first < end) {
        const Extent block = it->second;
        it = g_map.erase(it);
        if (block.end > end) return g_map.emplace_hint(it, end, block);
    }
    return it;
}

}  // namespace

void map_record(uint64_t addr, uint64_t size, uint32_t state, uint32_t perm) {
    const uint64_t end = addr + size;
    if (end <= addr) return;                   // empty, or past the last 64-bit address
    std::lock_guard lk(g_map_mu);
    const auto next = cut_out(addr, end);
    if (state != MapState::Free) g_map.emplace_hint(next, addr, Extent{end, state, perm});
}

MapBlock map_at(uint64_t addr) {
    std::lock_guard lk(g_map_mu);
    const auto next = g_map.upper_bound(addr);
    uint64_t gap = 0;
    if (next != g_map.begin()) {
        const auto& [start, block] = *std::prev(next);
        if (addr < block.end) return {start, block.end - start, block.state, block.perm};
        gap = block.end;
    }
    return {gap, (next == g_map.end() ? kVmEnd : next->first) - gap, MapState::Free, 0};
}

void map_clear() {
    std::lock_guard lk(g_map_mu);
    g_map.clear();
}

}  // namespace nxrt::mem
