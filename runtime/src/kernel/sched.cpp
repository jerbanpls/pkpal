// SPDX-License-Identifier: GPL-3.0-or-later
// Console core model. The application cores of the console (3 on Switch 1, 6 on Switch 2) are as many host processors; every guest
// thread's affinity is its core mask mapped onto them and its HOS priority is mapped onto six Windows priority bands with the dynamic
// boost off. One host processor per console core matters: threads of one core never run at the same time, and GetCurrentProcessorNumber
// names the thread's real core (Mario Kart World keeps per-core allocator state; with Switch 2's cores 3..5 folded onto 0..2 two cores
// shared that state and its loads crashed at a different place every run).
// Config: [sched] console_cores (default 1; env NXRT_SCHED_CONSOLE_CORES), [sched] host_cpus = hexadecimal mask of host processors to use,
// [sched] pick = auto (the fastest free physical cores, one hardware thread each; with fewer physical cores than console cores, see place_on_few_cores) | top (the old rule: every second processor from the top of the mask).
// [sched] affinity = soft (default) | strict. strict pins each thread to its core's processor (the model above). soft makes that processor the
// thread's ideal processor and lets it run on any processor of a wide pool (every usable processor except the physical core of processor 0, where
// most DPC and interrupt work lands): the p2 soak's 100+ ms stalls were ready threads pinned to one busy processor while the machine sat idle
// (debug note 422: idle 2000+ ms of CPU in the 100 ms window, one thread of ours holding the processor the whole window). Under soft, threads
// of one console core may run at the same time and GetCurrentProcessorNumber answers the thread's ideal core.
#include <windows.h>

#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <algorithm>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "kernel_internal.h"
#include "nxrt/config.h"
#include "nxrt/game.h"
#include "nxrt/kernel.h"
#include "nxrt/log.h"
#include "nxrt/text.h"

namespace nxrt::kernel {
namespace {

std::mutex g_lock;
bool g_done = false;
CoreModel g_info;
HANDLE g_slot_mutex = nullptr;

// The physical cores of processor group 0 inside `proc`, fastest first (a hybrid CPU reports a higher EfficiencyClass for its performance cores), each
// as the mask of its hardware threads inside `proc`. Empty when the system call fails.
std::vector<uint64_t> core_masks_fastest_first(uint64_t proc) {
    std::vector<uint64_t> out;
    DWORD len = 0;
    GetLogicalProcessorInformationEx(RelationProcessorCore, nullptr, &len);
    if (!len) return out;
    std::vector<uint8_t> buf(len);
    if (!GetLogicalProcessorInformationEx(RelationProcessorCore, reinterpret_cast<PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX>(buf.data()), &len)) return out;
    struct C { int eff; uint64_t mask; };
    std::vector<C> cores;
    for (DWORD off = 0; off < len;) {
        auto* e = reinterpret_cast<PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX>(buf.data() + off);
        if (e->Relationship == RelationProcessorCore && e->Processor.GroupCount >= 1 && e->Processor.GroupMask[0].Group == 0) {
            const uint64_t m = static_cast<uint64_t>(e->Processor.GroupMask[0].Mask) & proc;
            if (m) cores.push_back({e->Processor.EfficiencyClass, m});
        }
        off += e->Size;
    }
    std::stable_sort(cores.begin(), cores.end(), [](const C& a, const C& b) { return a.eff > b.eff || (a.eff == b.eff && (a.mask & (~a.mask + 1)) < (b.mask & (~b.mask + 1))); });
    for (const C& c : cores) out.push_back(c.mask);
    return out;
}

// The same cores, each as the mask of ONE hardware thread of the core (its lowest): a guest thread never shares a core with another guest thread, and
// never lands on an efficiency core while a performance core is free.
std::vector<uint64_t> cores_fastest_first(uint64_t proc) {
    std::vector<uint64_t> out = core_masks_fastest_first(proc);
    for (uint64_t& m : out) m &= ~m + 1;
    return out;
}

// Fewer physical cores than console cores (a 4-core / 8-thread laptop under Switch 2's six): one console core per physical core first, fastest first
// and the core of processor 0 last (it takes most DPC and interrupt work), then the rest on a second hardware thread of those cores in the same order,
// so no physical core holds three console cores while another holds one. Before this the every-second-processor rule found four processors and its
// fallback put cores (0,1) (2,3) (4,5) on the two threads of three physical cores and left the fourth idle (#694). Writes g_info.host_masks; false
// when the cores' hardware threads are fewer than the console cores. No slot: several nxrt processes on such a CPU share its processors.
bool place_on_few_cores(uint64_t proc, int nc) {
    std::vector<uint64_t> cores = core_masks_fastest_first(proc);
    if (cores.empty() || cores.size() >= static_cast<size_t>(nc)) return false;
    std::stable_partition(cores.begin(), cores.end(), [](uint64_t m) { return !(m & 1); });
    int n = 0;
    for (int pass = 0; pass < 2; ++pass)        // pass 0: a first hardware thread of every core, pass 1: a second one
        for (uint64_t& m : cores)
            if (n < nc && m) {
                const uint64_t b = m & (~m + 1);
                g_info.host_masks[n++] = b;
                m &= ~b;
            }
    if (n < nc) return false;
    NXLOG_I("sched", "console cores: %zu physical cores for %d console cores: one per core, then %d on a second hardware thread", cores.size(), nc, nc - static_cast<int>(cores.size()));
    return true;
}

// The processors of the physical core that holds processor 0 of group 0 (processor 0 and its SMT siblings). 1 when the call fails.
uint64_t cpu0_core_mask() {
    DWORD len = 0;
    GetLogicalProcessorInformationEx(RelationProcessorCore, nullptr, &len);
    if (!len) return 1;
    std::vector<uint8_t> buf(len);
    if (!GetLogicalProcessorInformationEx(RelationProcessorCore, reinterpret_cast<PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX>(buf.data()), &len)) return 1;
    for (DWORD off = 0; off < len;) {
        auto* e = reinterpret_cast<PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX>(buf.data() + off);
        if (e->Relationship == RelationProcessorCore && e->Processor.GroupCount >= 1 && e->Processor.GroupMask[0].Group == 0 &&
            (e->Processor.GroupMask[0].Mask & 1))
            return static_cast<uint64_t>(e->Processor.GroupMask[0].Mask);
        off += e->Size;
    }
    return 1;
}

int lowest_bit(uint64_t m) {
    for (int b = 0; b < 64; b++)
        if (m >> b & 1) return b;
    return 0;
}

// The preferred core when the mask has it, else the lowest of the mask.
int core_or_lowest(Cores c) {
    if (c.preferred >= 0 && (c.mask >> c.preferred & 1)) return c.preferred;
    return c.mask ? lowest_bit(c.mask) : 0;
}

// Slot k = the n fastest cores not taken by a lower slot (a named mutex per slot, held while the process lives). Slots of 3 and of 6
// cores have separate names, so a Switch 1 and a Switch 2 process side by side may overlap; two of one kind never do.
uint64_t take_core_slot(const std::vector<uint64_t>& cores, size_t n) {
    for (size_t k = 0; k + n <= cores.size(); k += n) {
        char name[64];
        if (n == 3) snprintf(name, sizeof name, "Local\\nxrt_core_slot_%zu", k / n);
        else snprintf(name, sizeof name, "Local\\nxrt_core_slot%zu_%zu", n, k / n);
        HANDLE m = CreateMutexA(nullptr, FALSE, name);
        if (!m) break;
        if (GetLastError() == ERROR_ALREADY_EXISTS) { CloseHandle(m); continue; }
        if (g_slot_mutex) CloseHandle(g_slot_mutex);
        g_slot_mutex = m;
        uint64_t mask = 0;
        for (size_t i = 0; i < n; ++i) mask |= cores[k + i];
        NXLOG_I("sched", "console cores: slot %zu of %zu, the %zu-th to %zu-th fastest physical cores (mask %llx); other nxrt processes take other slots", k / n, cores.size() / n, k + 1, k + n, (unsigned long long)mask);
        return mask;
    }
    return 0;
}

// The first free slot of six processors counted from the top of `proc` (a named mutex per slot, held while the process lives), so
// several games or test processes running side by side do not share processors. One process alone takes slot 0.
uint64_t take_slot(uint64_t proc) {
    int bits[64], nb = 0;
    for (int b = 63; b >= 0; b--)
        if (proc >> b & 1) bits[nb++] = b;
    const int per = 2 * (game::info().platform == game::Platform::Switch2 ? 6 : 3);   // two hardware threads per console core
    for (int k = 0; k < nb / per; k++) {
        char name[64];
        snprintf(name, sizeof name, "Local\\nxrt_console_cores_%d", k);
        HANDLE m = CreateMutexA(nullptr, FALSE, name);
        if (!m) break;
        if (GetLastError() == ERROR_ALREADY_EXISTS) { CloseHandle(m); continue; }
        if (g_slot_mutex) CloseHandle(g_slot_mutex);
        g_slot_mutex = m;
        uint64_t mask = 0;
        for (int i = per * k; i < per * k + per; i++) mask |= 1ull << bits[i];
        NXLOG_I("sched", "console cores in processor slot %d of %d (mask %llx); other nxrt processes take other slots", k, nb / per, (unsigned long long)mask);
        return mask;
    }
    if (nb < per) NXLOG_W("sched", "%d processors, fewer than %d for a processor slot: sharing the top of the affinity mask", nb, per);
    else NXLOG_W("sched", "every processor slot is held by other processes: sharing the top of the affinity mask");
    return proc;
}

void log_model() {
    std::string m;
    char buf[32];
    for (int i = 0; i < g_info.cores; ++i) {
        snprintf(buf, sizeof buf, " %llx", (unsigned long long)g_info.host_masks[i]);
        m += buf;
    }
    if (g_info.soft)
        NXLOG_I("sched", "console core model ON, affinity soft: ideal processors (as masks)%s for cores 0..%d, every guest thread may run on processors %llx (%d of them)",
                m.c_str(), g_info.cores - 1, (unsigned long long)g_info.pool, __builtin_popcountll(g_info.pool));
    else
        NXLOG_I("sched", "console core model ON, affinity strict: host masks%s for cores 0..%d", m.c_str(), g_info.cores - 1);
}

void init_locked() {
    if (g_done) return;
    g_done = true;
    g_info = CoreModel{};
    g_info.cores = game::info().platform == game::Platform::Switch2 ? 6 : 3;
    const int nc = g_info.cores;
    if (!config_get_bool("sched", "console_cores", true)) {
        NXLOG_I("sched", "console core model off ([sched] console_cores = 0)");
        return;
    }
    std::string aff = config_get_str("sched", "affinity", "soft");
    aff = nxrt::text::lower(std::move(aff));
    if (aff != "soft" && aff != "strict") NXLOG_W("sched", "[sched] affinity = %s is not soft or strict: soft", aff.c_str());
    g_info.soft = aff != "strict";
    DWORD_PTR proc = 0, sys = 0;
    GetProcessAffinityMask(GetCurrentProcess(), &proc, &sys);
    uint64_t usable = proc;
    std::string cpus = config_get_str("sched", "host_cpus", "");
    if (!cpus.empty()) {
        uint64_t want = _strtoui64(cpus.c_str(), nullptr, 16);
        if (want & usable) usable &= want;
        NXLOG_I("sched", "host_cpus %s: using processors %llx of %llx", cpus.c_str(), (unsigned long long)usable, (unsigned long long)proc);
    } else if (g_info.soft) {                   // soft: leave the physical core of processor 0 (DPCs, interrupts) out when enough remain
        const uint64_t trimmed = usable & ~cpu0_core_mask();
        if (cores_fastest_first(trimmed).size() >= static_cast<size_t>(nc)) usable = trimmed;
    }
    g_info.pool = usable;                       // soft: every guest thread's affinity; strict: the widened affinity of a starvation boost
    if (cpus.empty()) {
        bool top = config_get_str("sched", "pick", "auto") == "top";
        uint64_t chosen = 0;
        if (!top) {
            const std::vector<uint64_t> cores = cores_fastest_first(usable);
            if (cores.size() >= static_cast<size_t>(nc)) chosen = take_core_slot(cores, static_cast<size_t>(nc));
            else if (place_on_few_cores(usable, nc)) {
                g_info.active = true;
                log_model();
                return;
            }
        }
        if (chosen) {
            int k = 0;
            for (int b = 63; b >= 0 && k < nc; b--)
                if (chosen >> b & 1) g_info.host_masks[k++] = 1ull << b;
            g_info.active = k == nc;
            log_model();
            return;
        }
        usable = take_slot(usable);
    }
    int n = 0;
    for (int b = 63; b >= 0 && n < nc; b--)     // from the top, every second processor: not two hardware threads of one core
        if (usable >> b & 1) {
            g_info.host_masks[n++] = 1ull << b;
            b--;
        }
    g_info.active = n == nc;
    if (!g_info.active) {                       // second chance without skipping: any processors
        n = 0;
        for (int b = 63; b >= 0 && n < nc; b--)
            if (usable >> b & 1) g_info.host_masks[n++] = 1ull << b;
        g_info.active = n == nc;
    }
    if (g_info.active)
        log_model();
    else
        NXLOG_W("sched", "console core model NOT possible: fewer than %d usable host processors", nc);
}

}  // namespace

CoreModel core_model() {
    std::lock_guard<std::mutex> lk(g_lock);
    init_locked();
    return g_info;
}

// nn::os priorities run 0 (highest) .. 31 (lowest); HOS priority = nn::os + 28. Six bands under the model:
// <= 4, 5..8, 9..15, 16, 17, 18..31 (smo: 17 against 18 on one core decided a use-after-free race in 2 of 91 stage-entry runs).
int host_priority(int hos_prio) {
    const int nn = hos_prio - 28;
    if (core_model().active) {
        if (nn <= 4) return THREAD_PRIORITY_TIME_CRITICAL;
        if (nn <= 8) return THREAD_PRIORITY_HIGHEST;
        if (nn <= 15) return THREAD_PRIORITY_ABOVE_NORMAL;
        if (nn == 16) return THREAD_PRIORITY_NORMAL;
        if (nn == 17) return THREAD_PRIORITY_BELOW_NORMAL;
        return THREAD_PRIORITY_LOWEST;
    }
    if (nn <= 4) return THREAD_PRIORITY_HIGHEST;
    if (nn <= 15) return THREAD_PRIORITY_ABOVE_NORMAL;
    if (nn == 16) return THREAD_PRIORITY_NORMAL;
    if (nn <= 27) return THREAD_PRIORITY_BELOW_NORMAL;
    return THREAD_PRIORITY_LOWEST;
}

#ifdef _WIN32
namespace {

// Windows 11 gives a program whose windows are covered or minimised slower processor cores and late timers. This asks for neither, for the
// whole process and until it ends. A refusal is normal on older systems and under Wine.
void request_full_speed() {
    if (!config_get_bool("sched", "power_throttling", true)) {
        NXLOG_I("sched", "full speed behind other windows: not requested ([sched] power_throttling = false)");
        return;
    }
    const auto request = [](ULONG mechanisms) -> std::string {
        PROCESS_POWER_THROTTLING_STATE state{};
        state.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
        state.ControlMask = mechanisms;             // ours to decide, and StateMask 0 decides: not throttled
        if (SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &state, sizeof(state))) return "granted";
        return "refused, error " + std::to_string(GetLastError());
    };
    // Two requests: a Windows that does not know the timer part refuses the second one whole and keeps the first. A request replaces the one
    // before it, so the second names both.
    const std::string speed = request(PROCESS_POWER_THROTTLING_EXECUTION_SPEED);
    const std::string timer = request(PROCESS_POWER_THROTTLING_EXECUTION_SPEED | PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION);
    NXLOG_I("sched", "full speed behind other windows: processor speed %s; timer precision %s", speed.c_str(), timer.c_str());
}

}  // namespace
#endif

// The priority class nobody chose. High keeps the frame out of the background load, but only where the game leaves processors free: it keeps
// four hardware threads nine tenths busy, and at high Windows itself then waited, up to a second at a time.
static DWORD automatic_priority(bool interactive) {
    constexpr unsigned kRoomForOthers = 8;
    const unsigned threads = std::thread::hardware_concurrency();      // 0: not known
    if (!interactive) return 0;
    if (threads == 0 || threads >= kRoomForOthers) return HIGH_PRIORITY_CLASS;
    NXLOG_I("sched", "process priority class: left alone, as %u processor threads are too few for the game to go before everything else", threads);
    return 0;
}

void set_process_priority(bool interactive) {
#ifdef _WIN32
    request_full_speed();
#endif
    std::string v = config_get_str("sched", "priority_class", "auto");
    v = nxrt::text::lower(std::move(v));
    DWORD cls = 0;
    if (v == "high") cls = HIGH_PRIORITY_CLASS;
    else if (v == "above_normal" || v == "above") cls = ABOVE_NORMAL_PRIORITY_CLASS;
    else if (v == "normal") cls = NORMAL_PRIORITY_CLASS;
    else if (v == "auto") cls = automatic_priority(interactive);
    else NXLOG_W("sched", "[sched] priority_class = %s is not auto, high, above_normal or normal: left alone", v.c_str());
    if (!cls) return;
    if (SetPriorityClass(GetCurrentProcess(), cls)) NXLOG_I("sched", "process priority class: %s", cls == HIGH_PRIORITY_CLASS ? "high" : cls == ABOVE_NORMAL_PRIORITY_CLASS ? "above normal" : "normal");
    else NXLOG_W("sched", "SetPriorityClass failed, error %lu", static_cast<unsigned long>(GetLastError()));
}

void give_way() {
    GuestThread* t = this_thread();
    if (t && t->boosted.load(std::memory_order_relaxed)) YieldProcessor();   // boosted: a hand-over would give its time slice to the program that starves it
    else SwitchToThread();
}

int this_core() {
    CoreModel si = core_model();
    GuestThread* t = this_thread();
    if (si.active && si.soft) {                     // soft: the thread's ideal core (a core of its mask), whatever processor it is on
        if (!t) return 0;
        return core_or_lowest(t->cores.load(std::memory_order_relaxed));
    }
    if (si.active) {
        PROCESSOR_NUMBER pn{};
        GetCurrentProcessorNumberEx(&pn);
        if (pn.Group == 0)
            for (int i = 0; i < si.cores; i++)
                if (si.host_masks[i] >> pn.Number & 1) return i;
    }
    return t ? std::max(t->cores.load(std::memory_order_relaxed).preferred, 0) : 0;
}

void place_thread(GuestThread& t) {
    HANDLE h = static_cast<HANDLE>(t.host_handle());
    if (!h) return;
    const Cores cores = t.cores.load(std::memory_order_relaxed);
    CoreModel si = core_model();
    if (si.active && si.soft) {
        // The pool as affinity, the console core's processor as the ideal one: Windows runs the thread there when it is free and on any idle
        // processor of the pool otherwise, instead of leaving it ready behind whatever holds that one processor.
        const int c = core_or_lowest(cores);
        const DWORD_PTR m = static_cast<DWORD_PTR>(si.pool);
        SetThreadAffinityMask(h, m);
        PROCESSOR_NUMBER pn{};
        pn.Group = 0;
        pn.Number = static_cast<BYTE>(lowest_bit(si.host_masks[c % si.cores]));
        SetThreadIdealProcessorEx(h, &pn, nullptr);
        SetThreadPriorityBoost(h, TRUE);            // Windows' dynamic boost off
        t.host_processors.store(m, std::memory_order_relaxed);
    } else if (si.active) {
        DWORD_PTR m = 0;
        for (int i = 0; i < 6; i++)                 // a core the model lacks (core 3..5 under a 3-core model) shares a host processor
            if (cores.mask >> i & 1) m |= static_cast<DWORD_PTR>(si.host_masks[i % si.cores]);
        if (!m) m = static_cast<DWORD_PTR>(si.host_masks[0]);
        SetThreadAffinityMask(h, m);
        SetThreadPriorityBoost(h, TRUE);            // Windows' dynamic boost off
        t.host_processors.store(m, std::memory_order_relaxed);
    }
    SetThreadPriority(h, host_priority(t.priority.load(std::memory_order_relaxed)));
}

}  // namespace nxrt::kernel
