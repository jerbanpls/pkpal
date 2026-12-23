// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
// Information SVC group (include/nxrt/svc.h): what machine and process the game runs in. Numbers and registers: switchbrew "SVC". The game
// sizes its heap from these answers. Every call answers a result in w0 and a value in x1, which is 0 on an error.
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <iterator>
#include <memory>
#include <mutex>

#include "nxrt/game.h"
#include "nxrt/abi.h"
#include "nxrt/clock.h"
#include "nxrt/config.h"
#include "nxrt/entropy.h"
#include "nxrt/kernel.h"
#include "nxrt/log.h"
#include "nxrt/memory.h"
#include "nxrt/module.h"
#include "nxrt/svc.h"
#include "kernel_internal.h"
#include "svc_call.h"

namespace nxrt {
namespace kernel {
namespace {
ProcessQueries g_hooks;     // set once before the guest runs (nxrt::init)
}  // namespace

void set_process_queries(const ProcessQueries& h) { g_hooks = h; }

namespace detail {
const ProcessQueries& process_queries() { return g_hooks; }
std::string process_state_text() { return g_hooks.state_report ? g_hooks.state_report() : std::string("(no state report registered)\n"); }
}  // namespace detail
}  // namespace kernel

namespace {

constexpr const char* kTag = "svc";
constexpr uint64_t kTotalMemorySwitch2 = 0x2A0000000;    // 10.5 GiB
constexpr uint64_t kTotalMemoryAvailable = 0xCD500000;   // about 3.2 GiB, a Switch 1 application's pool
constexpr uint64_t kFixedOverhead = 64ull << 20;         // counted as used; svcSetHeapSize leaves the same room
constexpr uint64_t kDefaultProcessId = 0x51;
constexpr uint64_t kAllCores = ~0ull;                    // sub-type of the thread ticks
std::atomic<uint64_t> g_added_memory{0};   // svc_add_total_memory: on top of a configured app_memory_mb only

}  // namespace
void svc_add_total_memory(uint64_t bytes, const char* why) {
    const uint64_t added = g_added_memory.fetch_add(bytes) + bytes;
    const int64_t mb = config_get_int("memory", "app_memory_mb", 0);
    if (mb <= 0) {   // the platform default already leaves the room (10.5 GiB on Switch 2)
        NXLOG_I("svc", "told memory: +%llu MiB for %s not added: no [memory] app_memory_mb, the platform default is used",
                static_cast<unsigned long long>(bytes >> 20), why);
        return;
    }
    const uint64_t told = (static_cast<uint64_t>(mb) << 20) + added;
    NXLOG_I("svc", "told memory: [memory] app_memory_mb %lld + %llu MiB for %s = %llu MiB", static_cast<long long>(mb),
            static_cast<unsigned long long>(bytes >> 20), why, static_cast<unsigned long long>(told >> 20));
}
uint64_t svc_total_memory() {
    const int64_t mb = config_get_int("memory", "app_memory_mb", 0);
    if (mb > 0) return (static_cast<uint64_t>(mb) << 20) + g_added_memory.load();
    // Switch 2 applications get far more memory (12 GiB console): 10.5 GiB, inside nxrt's 12 GiB heap region.
    return game::info().platform == game::Platform::Switch2 ? kTotalMemorySwitch2 : kTotalMemoryAvailable;
}
namespace {

using svc_call::entry;
using Answer = svc_call::Answer<1>;
Answer value(uint64_t v) { return {kernel::kOk, v}; }
Answer error(uint32_t result) { return {result, 0}; }

uint64_t used_memory() {
    uint64_t used = svc_current_heap_size() + kFixedOverhead;
    for (const Module* m : modules()) used += m->size();
    return used;
}

// One seed per run and never the same in two runs: the SDK makes the player's UUID from it, and equal UUIDs refuse each other in local play.
uint64_t entropy_seed() {
    static const uint64_t seed = [] {
        if (config_has("process", "entropy_seed")) return static_cast<uint64_t>(config_get_int("process", "entropy_seed"));
        uint64_t drawn = 0;
        entropy::fill(&drawn, sizeof drawn);
        return drawn ? drawn : 0x9E3779B97F4A7C15;
    }();
    return seed;
}

Answer exception_context_page() {
    static std::mutex mu;
    static uint64_t page = 0;
    std::lock_guard lk(mu);
    if (!page || !mem::is_mapped(page, mem::kPage)) page = mem::alloc_kernel(mem::kPage);
    return page ? value(page) : error(kernel::kOutOfMemory);
}

// Processor time of a host thread in console ticks.
uint64_t thread_ticks(HANDLE thread) {
    FILETIME created, exited, system, user;
    if (!GetThreadTimes(thread, &created, &exited, &system, &user)) return 0;
    const auto ns = [](const FILETIME& t) { return (static_cast<uint64_t>(t.dwHighDateTime) << 32 | t.dwLowDateTime) * 100; };
    return clock::ns_to_ticks(ns(system) + ns(user));
}

Answer thread_ticks_info(uint32_t handle, uint64_t core) {
    const std::shared_ptr<kernel::KernelObject> object = kernel::object_of(handle);
    if (!object && handle != kernel::kThisThread) return error(kernel::kInvalidHandle);
    if (core != kAllCores && core > 7) return error(kernel::kInvalidCombination);
    const auto thread = std::dynamic_pointer_cast<kernel::GuestThread>(object);
    if (!thread || !thread->host_handle()) return value(0);
    if (core != kAllCores && static_cast<int>(core) != thread->cores.load(std::memory_order_relaxed).preferred) return value(0);   // the whole time counts for the preferred core
    return value(thread_ticks(thread->host_handle()));
}

Answer get_info(uint32_t type, uint32_t handle, uint64_t sub) {
    const auto only_sub_0 = [sub](uint64_t v) { return sub ? error(kernel::kInvalidCombination) : value(v); };
    const kernel::ProcessQueries& hooks = kernel::detail::process_queries();
    switch (type) {
        case 0: return value((1ull << kernel::game_core_count()) - 1);   // core mask
        case 1: return value(0x0FFFFFFFF0000000);                       // priority mask: 28 to 59
        case 2: return value(mem::kAliasBase);
        case 3: return value(mem::kAliasSize);
        case 4: return value(mem::kHeapBase);
        case 5: return value(mem::kHeapMax);
        case 6:                                                         // total memory, with and without the system's part
        case 21: return value(svc_total_memory());
        case 7:                                                         // used memory, the same two
        case 22: return value(used_memory());
        case 8:                                                         // debugger attached
        case 9:                                                         // resource limit handle
        case 10: return value(0);                                       // idle ticks
        case 11: return sub > 7 ? error(kernel::kInvalidCombination) : value(entropy_seed() ^ (sub * 0x9E3779B97F4A7C15));
        case 12: return value(mem::kAslrBase);
        case 13: return value(mem::kAslrSize);
        case 14: return value(mem::kStackBase);
        case 15: return value(mem::kStackSize);
        case 16: {   // system resource size: not 0 makes the SDK use its virtual address memory manager
            const uint64_t title = hooks.system_resource_size ? hooks.system_resource_size() : 0;
            return value(static_cast<uint64_t>(config_get_int("process", "system_resource_size", static_cast<int64_t>(title))));
        }
        case 17: return value(0);                                       // system resource used
        case 18: return value(hooks.program_id ? hooks.program_id() : 0);
        case 20: return exception_context_page();
        case 23: return value(1);                                       // is an application
        case 25:                                                        // thread ticks, new and old number
        case 0xF0000002: return thread_ticks_info(handle, sub);
        case 28: return only_sub_0(0);                                  // extra alias size
        case 29: return only_sub_0(mem::kRemoteBase);
        case 30: return only_sub_0(mem::kRemoteSize);
        case 31:                                                        // remote memory used, and its peak
        case 32: return value(0);
        case 33: return value(mem::kPage);
        case 36: return value(1ull << 39);                              // address space size
        case 37:                                                        // shadow stack region
        case 38: return value(0);
    }
    NXLOG_W(kTag, "GetInfo: unknown type %u, sub-type 0x%llx", type, static_cast<unsigned long long>(sub));
    return error(kernel::kInvalidCombination);   // not the console's "invalid enum": the game runs with this one
}

Answer get_system_info(uint32_t type, uint32_t /*handle*/, uint64_t sub) {
    constexpr uint64_t kPoolSize[] = {4ull << 30, 512ull << 20, 256ull << 20, 256ull << 20};
    if (type == 0 && sub < std::size(kPoolSize)) return value(kPoolSize[sub]);
    if (type == 1 && sub < std::size(kPoolSize)) return value(sub == 0 ? used_memory() : 0);
    if (type == 2 && sub < 2) return value(kDefaultProcessId);          // lowest and highest id of the first processes
    return error(kernel::kInvalidCombination);
}

// Resources: memory, threads, events, transfer memories, sessions.
Answer get_limit(uint32_t /*handle*/, uint32_t resource) {
    constexpr uint64_t kLimit[] = {0, 0x200, 0x600, 0x80, 0x80};
    if (resource >= std::size(kLimit)) return error(kernel::kInvalidCombination);
    return value(resource == 0 ? svc_total_memory() : kLimit[resource]);
}

Answer get_limit_current(uint32_t /*handle*/, uint32_t resource) {
    switch (resource) {
        case 0: return value(svc_current_heap_size());
        case 1: return value(std::max<uint64_t>(kernel::running_thread_count(), 1));
        case 2:
        case 3:
        case 4: return value(0);
    }
    return error(kernel::kInvalidCombination);
}

Answer get_process_id(uint32_t handle) {
    return handle == kernel::kThisProcess ? value(svc_process_id()) : error(kernel::kInvalidHandle);
}

Answer get_thread_id(uint32_t handle) {
    const auto thread = kernel::object_as<kernel::GuestThread>(handle);
    return thread ? value(thread->id) : error(kernel::kInvalidHandle);
}

Answer get_process_info(uint32_t /*handle*/, uint32_t type) {
    constexpr uint64_t kStarted = 2;
    return type == 0 ? value(kStarted) : error(kernel::kInvalidCombination);
}

// All inputs start at x1: x0 is where the caller wants the value.
constexpr svc_call::Entry kCalls[] = {
    entry<0x24, get_process_id, 1>,
    entry<0x25, get_thread_id, 1>,
    entry<0x29, get_info, 1>,
    entry<0x30, get_limit, 1>,
    entry<0x31, get_limit_current, 1>,
    entry<0x37, get_limit_current, 1>,   // the peak: no separate figure is kept
    entry<0x6F, get_system_info, 1>,
    entry<0x7C, get_process_info, 1>,
};

}  // namespace

uint64_t svc_process_id() { return static_cast<uint64_t>(config_get_int("process", "pid", kDefaultProcessId)); }

void svc_register_info_group() { svc_call::install(kCalls); }

}  // namespace nxrt
