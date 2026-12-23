// SPDX-License-Identifier: GPL-3.0-or-later
// Pool residency ([nvn] pool_residency, nvn_pool_residency.h). The copies of nvn_gpu_pool.cpp serve a draw only once every page it reads is
// valid in the copy; until then, and for pages the game rewrites every frame (hot), past the copies' cap, while a granule waits for its
// bind or past the arming budget, the draw reads the pool: host memory, over PCIe. On an APU that memory is the GPU's own; on a discrete card
// without resizable BAR and with 4-6 GB of video memory those reads were a large part of the frame (#693: a GTX 1650 and an RTX 2060
// GPU-bound at 25-76 ms, 55-66 MiB of hot pages and up to 7M binds a period left in the pools).
//
// With the residency on, a vertex, index or uniform read of a pool is served from the copy at once:
//   - the granules it touches take their memory now (sparse_reserve) and are bound, and waited for, when the submission's recording ends
//     (sparse_flush_sync), before it reaches the queue;
//   - pages the copy does not hold are copied from the pool by the submission's prologue (Frame::prologue: a command buffer of the same
//     submission that runs before it), so the draw finds them there; a page is tracked after its copy like the copies' own (valid until
//     the CPU writes it) or, when it is hot, has another view (banned) or the arming budget is used up, copied for this submission only and
//     again in the next one that reads it;
//   - the cap is the driver's memory budget minus a reserve, not a quarter of the video memory.
// Idea from pokopia-native (MIT), windows/src/nxrt/vk/vk_mem.c and vk_replay.c: every binding through vkm_use into a device-local mirror,
// hot pages copied once per submission into its upload command buffer, never a read of host memory.
//
// Render-thread cost (#693 follow-up: nvn-render 440-455 ms/s with the residency off, 500-720 with it on, on an RTX 2060), also after
// vk_mem.c: a read the submission already made current is answered from a small memo (vkm_use's memo[MEMO_N]) without walking its pages;
// the prologue's copies are gathered during the recording and written at its end as one vkCmdCopyBuffer per source with adjacent regions
// merged (vk_mem.c: one copy with up to 256 regions per pool), not one command per read; the per-page checks run word by word where the
// pool's bitmaps allow. The 10 s line gives the render thread's time in the residency: resolving reads, building the prologue, binds.
//
// A read still goes to the pool, counted by reason in the 10 s line: a GPU write into those pages recorded earlier in the same submission
// (the prologue ran before it), a compute result newer in the copy (the copies' compute-out logic serves it), no copy or no sparse copy for
// the pool, a range over kMaxReadBytes, no video memory left for a granule, or no prologue (the submission can be cut into pieces).
#include "nvn_pool_residency.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "nxrt/config.h"
#include "nxrt/log.h"
#include "nxrt/perf_report.h"
#include "nxrt/write_watch.h"
#include "nvn_gpu_pool_internal.h"
#include "nvn_pool_residency_detect.h"

namespace nxrt::nvn::be::gpu {
namespace pool_detail {
namespace {

constexpr const char* kTag = "nvn.pool";
constexpr uint64_t kMaxReadBytes = 256ull << 20;          // a read over this many bytes stays in the pool (no such read was seen)
constexpr uint64_t kReserveMin = 512ull << 20;            // video memory the copies leave to textures and render targets, at least ...
constexpr uint64_t kReserveDiv = 8;                       // ... and an eighth of the video memory
constexpr int64_t kLogPeriodNs = 10'000'000'000;          // the summary line
constexpr int kMemoN = 32;                                // reads made current in this submission, remembered (vk_mem.c MEMO_N 16)

enum Why : int {
    kWhyGpuWritten = 0,    // a GPU write into the pages recorded earlier in this submission
    kWhyCompute,           // a compute result newer in the copy: the copies' own logic
    kWhyNoCopy,            // the pool has no copy (virtual, shader code, lazy, untracked, past its end)
    kWhyNotSparse,         // the copy is made of chunks
    kWhyTooLarge,          // over kMaxReadBytes
    kWhyNoMemory,          // no video memory under the cap for a granule (or it is being unbound)
    kWhyNoImport,          // the pool part cannot be imported to copy from
    kWhyNoPrologue,        // no prologue command buffer (gpu_split, or the allocation failed)
    kWhyNoSubmission,      // read outside a submission's recording
    kWhyFailed,            // off for the session after a granule bind failed
    kWhyCount
};
constexpr const char* kWhyName[kWhyCount] = {"GPU-written in this submission", "compute result", "no copy", "not sparse", "over 256 MiB",
                                             "no video memory", "no import", "no prologue", "outside a submission", "off after a bind failure"};
constexpr const char* kUseName[3] = {"vertex", "index", "uniform"};
constexpr const char* kKindName[4] = {"other", "vertex", "index", "uniform"};     // res_use: 0 = armed by the copies' own logic

struct Mode {
    bool on = false;
    bool sparse = false;               // residency_wants_sparse
    std::string setting;               // [nvn] pool_residency as read
    std::string source;                // where the setting came from (the log line)
    std::string why;                   // the log line's reason
    uint64_t vram = 0, bar = 0;
    int budget_heap = -1;              // VK_EXT_memory_budget: the heap whose budget is read (-1: no extension)
};

struct Stats {     // render thread; the 10 s line shows the period's and resets them
    int64_t served[3] = {}, left[3] = {}, why[3][kWhyCount] = {};
    int64_t tracked_bytes = 0, once_bytes = 0, hot_once_bytes = 0;     // copied by prologues: then tracked / for one submission (of it: hot pages)
    int64_t runs = 0, regions = 0, cmds = 0, prologues = 0, granules = 0, flushes = 0, flush_fail = 0;
    int64_t memo_hits = 0, misses = 0;
    int64_t resolve_ns = 0, build_ns = 0, flush_ns = 0, flush_max_ns = 0;
    int64_t rewrites[4][3] = {};       // CPU writes after a copy (one write fault each) by kind, by age: <= 4, <= residency_hot_rule().gap, more presents
    int64_t went_hot[4] = {};
};

// a read already made current in this submission: [first, last] of m, while no GPU write was recorded and no write fault happened since
struct Memo {
    const Mirror* m = nullptr;
    uint64_t first = 0, last = 0;
    uint64_t wepoch = 0, faults = 0;
};

struct Pending {     // a prologue copy gathered during the recording (end_submit writes them)
    VkBuffer src = VK_NULL_HANDLE, dst = VK_NULL_HANDLE;
    VkBufferCopy r{};
};

struct State {
    Frame* f = nullptr;                // the submission being recorded
    uint64_t serial = 0;
    VkCommandBuffer pre = VK_NULL_HANDLE;
    bool pre_tried = false;            // Frame::prologue asked in this submission (null: no second ask)
    bool reserved = false;             // a granule was taken in this submission (or one it reads is still being bound)
    std::vector<std::pair<Mirror*, uint32_t>> taken;    // those granules: each must be bound once sparse_flush_sync returns
    std::vector<Pending> pending;      // this submission's prologue copies
    Memo memo[kMemoN];
    unsigned memo_i = 0;
    uint64_t wepoch = 1;               // bumped by each GPU write recorded (residency_note_gpu_write): the memo's entries before it are stale
    bool failed = false;               // a bind failed: the residency serves nothing more this session (the copies' own logic decides)
    bool lost = false;                 // the device was lost (noted once)
    uint32_t cap_at = UINT32_MAX;      // present count of the cap's last reading
    uint64_t cap = 0, headroom = 0;
    Stats st;
    int64_t log_at = 0;
    uint64_t faults_at = 0;            // mem::ww::faults() at the last line
};
constexpr uint64_t kGranPages = kMirrorGranule / kPageBytes;
State g_r;
std::vector<VkBufferCopy> g_copy;

int64_t now_ns() { return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

bool device_has_ext(VkPhysicalDevice pd, const char* name) {
    uint32_t n = 0;
    if (vkEnumerateDeviceExtensionProperties(pd, nullptr, &n, nullptr) != VK_SUCCESS || !n) return false;
    std::vector<VkExtensionProperties> e(n);
    if (vkEnumerateDeviceExtensionProperties(pd, nullptr, &n, e.data()) != VK_SUCCESS) return false;
    for (const VkExtensionProperties& x : e)
        if (std::strcmp(x.extensionName, name) == 0) return true;
    return false;
}

Mode decide() {
    Mode m;
    m.setting = config_get_str("nvn", "pool_residency", "auto");
    // the launcher writes the key into the game ini ([nvn] pool_residency); env NXRT_NVN_POOL_RESIDENCY wins over it
    m.source = std::getenv("NXRT_NVN_POOL_RESIDENCY") ? "environment" : config_has("nvn", "pool_residency") ? "launcher / game ini" : "default";
    VkPhysicalDevice pd = device().physical();
    bool discrete = false;
    std::string gpu = "unknown GPU";
    if (pd) {
        VkPhysicalDeviceProperties pp{};
        vkGetPhysicalDeviceProperties(pd, &pp);
        discrete = pp.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU;
        gpu = pp.deviceName;
        VkPhysicalDeviceMemoryProperties mp{};
        vkGetPhysicalDeviceMemoryProperties(pd, &mp);
        for (uint32_t h = 0; h < mp.memoryHeapCount; ++h) {
            if (!(mp.memoryHeaps[h].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT)) continue;
            if (mp.memoryHeaps[h].size > m.vram) {
                m.vram = mp.memoryHeaps[h].size;
                m.budget_heap = static_cast<int>(h);
            }
            for (uint32_t t = 0; t < mp.memoryTypeCount; ++t)
                if (mp.memoryTypes[t].heapIndex == h && (mp.memoryTypes[t].propertyFlags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT))
                    m.bar = std::max<uint64_t>(m.bar, mp.memoryHeaps[h].size);
        }
        if (!device_has_ext(pd, VK_EXT_MEMORY_BUDGET_EXTENSION_NAME)) m.budget_heap = -1;
    }
    const gfx::DeviceFeatures& ft = device().features();
    const bool sparse_ok = ft.sparse_binding && ft.sparse_residency_buffer && ft.sparse_queue;
    const std::string sv = config_get_str("nvn", "mirror_sparse", "auto");
    const bool sparse_allowed = !(sv == "off" || sv == "0" || sv == "false");
    const bool rebar = m.bar > perf::kBarWindowMaxBytes;

    // the hardware the detector judges (nvn_pool_residency_detect.h)
    DetectHw hw;
    hw.gpu = gpu;
    hw.discrete = discrete;
    hw.rebar = rebar;
    hw.vram = m.vram;
    hw.bar = m.bar;
    hw.sparse = sparse_ok && sparse_allowed;
    hw.copies_on = mirror_enabled();
    hw.split = split_budget_ticks() != 0;

    const bool on_set = m.setting == "on" || m.setting == "1" || m.setting == "true";
    const bool auto_set = !on_set && m.setting != "off" && m.setting != "0" && m.setting != "false";
    // auto: the detector applies a verdict from an earlier session (never one from this session) and runs its self-check, or collects
    const DetectPlan plan = detect_start(hw, auto_set ? "auto" : on_set ? "on" : "off");
    const bool asked = on_set || (auto_set && plan.apply);
    if (!asked) m.why = auto_set ? "auto: " + plan.why : "off";
    else if (!mirror_enabled()) m.why = "the device-local copies are off ([nvn] pool_mirror / Faster GPU Memory)";
    else if (!discrete) m.why = "not a discrete GPU (its video memory is system memory)";
    else if (!sparse_ok) m.why = "the device cannot bind sparse buffers";
    else if (!sparse_allowed) m.why = "[nvn] mirror_sparse = off";
    else if (hw.split) m.why = "[nvn] gpu_split is on (a submission's pieces reach the queue before its prologue exists)";
    else m.on = true;
    if (m.on) {
        m.sparse = true;
        m.why = on_set ? "[nvn] pool_residency = on" : "auto: " + plan.why;
    } else if (auto_set && plan.apply) {
        detect_note_fallback(("the residency cannot run: " + m.why).c_str());     // the hardware gate passed, so this should not happen
    }
    NXLOG_I(kTag, "pool residency: %s (%s; setting '%s' from the %s; %s, %s GPU, %llu MiB of video memory, %llu MiB of it host-visible: resizable BAR %s; "
            "sparse buffers %s; memory budget %s)",
            m.on ? "on" : "off", m.why.c_str(), m.setting.c_str(), m.source.c_str(), gpu.c_str(), discrete ? "discrete" : "not a discrete",
            static_cast<unsigned long long>(m.vram >> 20), static_cast<unsigned long long>(m.bar >> 20), rebar ? "on" : "off",
            sparse_ok ? (sparse_allowed ? "yes" : "yes, turned off") : "no", m.budget_heap >= 0 ? "VK_EXT_memory_budget" : "none (half the video memory)");
    if (m.on)
        NXLOG_I(kTag, "pool residency: hot rule: a page rewritten %u times in a row, each within %u presents of its copy, stays writable for %u presents "
                "and is copied once per submission that reads it", static_cast<unsigned>(residency_hot_rule().hits), residency_hot_rule().gap, residency_hot_rule().hold);
    return m;
}

const Mode& mode() {
    static const Mode m = decide();
    return m;
}

// The heap's budget and usage (VK_EXT_memory_budget). False: not available.
bool read_budget(uint64_t* budget, uint64_t* usage) {
    const Mode& m = mode();
    if (m.budget_heap < 0) return false;
    VkPhysicalDeviceMemoryBudgetPropertiesEXT b = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT};
    VkPhysicalDeviceMemoryProperties2 p = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2, &b};
    vkGetPhysicalDeviceMemoryProperties2(device().physical(), &p);
    *budget = b.heapBudget[m.budget_heap];
    *usage = b.heapUsage[m.budget_heap];
    return *budget != 0;
}

void log_period() {
    const int64_t t = now_ns();
    if (!g_r.log_at) {
        g_r.log_at = t;
        g_r.faults_at = mem::ww::faults();
    }
    if (t - g_r.log_at < kLogPeriodNs) return;
    const double s = static_cast<double>(t - g_r.log_at) / 1e9;
    g_r.log_at = t;
    Stats& st = g_r.st;
    char why[1024] = "";
    size_t n = 0;
    for (int u = 0; u < 3; ++u)
        for (int i = 0; i < kWhyCount; ++i)
            if (st.why[u][i] && n < sizeof why)
                n += static_cast<size_t>(std::snprintf(why + n, sizeof why - n, "%s%s %s %lld", n ? ", " : "", kUseName[u], kWhyName[i], static_cast<long long>(st.why[u][i])));
    char rw[512] = "";
    size_t rn = 0;
    for (int k = 0; k < 4; ++k) {
        const int64_t all = st.rewrites[k][0] + st.rewrites[k][1] + st.rewrites[k][2];
        if (!all && !st.went_hot[k]) continue;
        if (rn < sizeof rw)
            rn += static_cast<size_t>(std::snprintf(rw + rn, sizeof rw - rn, "%s%s %lld (%lld/%lld/%lld, %lld went hot)", rn ? ", " : "", kKindName[k],
                                                    (long long)all, (long long)st.rewrites[k][0], (long long)st.rewrites[k][1], (long long)st.rewrites[k][2],
                                                    (long long)st.went_hot[k]));
    }
    const uint64_t faults = mem::ww::faults();
    const uint64_t dfaults = faults - g_r.faults_at;
    g_r.faults_at = faults;
    uint64_t budget = 0, usage = 0;
    const bool have_budget = read_budget(&budget, &usage);
    // "left to the copies": the copies' own logic then serves the read from the copy when its pages are valid there, else from the pool
    // (their counts are the `pool mirrors:` line's)
    NXLOG_I(kTag, "pool residency, last %.1f s: reads served from the copy (vertex/index/uniform) %lld/%lld/%lld (%lld from the memo), left to the copies' own logic "
            "%lld/%lld/%lld (%s); prologue copies of %lld runs in %lld regions, %lld vkCmdCopyBuffer, %lld submissions: %.1f MiB tracked after, %.1f MiB for one "
            "submission (hot pages %.1f MiB); granules taken %lld, bind waits %lld (%.2f ms, longest %.2f ms, %lld failed); copies %llu MiB of a cap of %llu MiB "
            "(blocks %llu MiB)%s",
            s, (long long)st.served[0], (long long)st.served[1], (long long)st.served[2], (long long)st.memo_hits, (long long)st.left[0], (long long)st.left[1],
            (long long)st.left[2], n ? why : "none", (long long)st.runs, (long long)st.regions, (long long)st.cmds, (long long)st.prologues,
            st.tracked_bytes / 1048576.0, st.once_bytes / 1048576.0, st.hot_once_bytes / 1048576.0, (long long)st.granules, (long long)st.flushes,
            st.flush_ns / 1e6, st.flush_max_ns / 1e6, (long long)st.flush_fail, static_cast<unsigned long long>(g_mirror_bytes >> 20),
            static_cast<unsigned long long>(g_r.cap >> 20), static_cast<unsigned long long>(sparse_block_bytes() >> 20),
            have_budget ? (std::string("; driver budget ") + std::to_string(budget >> 20) + " MiB, used " + std::to_string(usage >> 20) + " MiB").c_str() : "");
    // the render thread's time in the residency (ms per second of the period) and the CPU's write faults on the pools, by cause
    NXLOG_I(kTag, "pool residency, last %.1f s: render thread %.1f ms/s (resolving %lld reads not in the memo %.1f, building prologues %.1f, waiting for binds %.1f); "
            "write faults %llu (%.0f/s), CPU writes after a copy by kind (within 4/%u/more presents of the copy): %s",
            s, (st.resolve_ns + st.build_ns + st.flush_ns) / 1e6 / s, (long long)st.misses, st.resolve_ns / 1e6 / s, st.build_ns / 1e6 / s,
            st.flush_ns / 1e6 / s, static_cast<unsigned long long>(dfaults), static_cast<double>(dfaults) / s, residency_hot_rule().gap, rn ? rw : "none");
    st = Stats{};
}

void count_host(int use, Why why) {
    g_r.st.left[use % 3]++;
    g_r.st.why[use % 3][why]++;
}

// A granule bind failed: pages of the granules this submission took that are not bound lose their validity (the prologue's copies went
// nowhere), and the residency serves nothing more this session. The draws already recorded may read zeros from them for this one frame.
void fail_submission(uint64_t serial) {
    int lost = 0;
    for (const auto& [m, g] : g_r.taken) {
        if (m->gstate[g] == kGranBound) continue;
        ++lost;
        const uint64_t first = uint64_t{g} * kGranPages, n = std::min(m->npages, first + kGranPages) - first;
        mem::ww::invalidate(m->ww, first, n);
        for (uint64_t p = first; p < first + n; ++p) {
            m->copied_at[static_cast<size_t>(p)] = 0;
            bit_put(m->used, p, false);
            if (!m->res_sub.empty()) m->res_sub[static_cast<size_t>(p)] = 0;
        }
    }
    g_r.failed = true;
    detect_note_fallback("a granule bind failed");
    NXLOG_E(kTag, "pool residency: binding the granules of submission %llu failed (%d of %zu taken not bound): off for the rest of the session, the pool "
            "copies' own logic serves every read from now on; that submission's draws may read zeros from those granules",
            static_cast<unsigned long long>(serial), lost, g_r.taken.size());
}

// The prologue command buffer, made at the first copy of the submission (null: none, the read goes to the pool).
VkCommandBuffer prologue() {
    if (g_r.pre || g_r.pre_tried || !g_r.f) return g_r.pre;
    g_r.pre_tried = true;
    g_r.pre = g_r.f->prologue();
    if (g_r.pre) ++g_r.st.prologues;
    return g_r.pre;
}

// The gathered copies into the prologue: a full barrier first (earlier submissions' GPU writes into the pools land before the copies read
// them, and their draws still reading the copy finish before the copies overwrite it), then one vkCmdCopyBuffer per source and copy with
// its regions sorted and adjacent ones merged, then the closing barrier (the copies land before anything of the submission reads them).
void write_prologue() {
    if (!g_r.pre || g_r.pending.empty()) return;
    const int64_t t0 = now_ns();
    VkMemoryBarrier2 b = {VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
    b.srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    b.srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT | VK_ACCESS_2_MEMORY_READ_BIT;
    b.dstStageMask = VK_PIPELINE_STAGE_2_COPY_BIT;
    b.dstAccessMask = VK_ACCESS_2_TRANSFER_READ_BIT | VK_ACCESS_2_TRANSFER_WRITE_BIT;
    VkDependencyInfo di = {VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    di.memoryBarrierCount = 1;
    di.pMemoryBarriers = &b;
    vkCmdPipelineBarrier2(g_r.pre, &di);
    std::vector<Pending>& v = g_r.pending;
    std::sort(v.begin(), v.end(), [](const Pending& a, const Pending& c) {
        if (a.src != c.src) return a.src < c.src;
        if (a.dst != c.dst) return a.dst < c.dst;
        return a.r.srcOffset < c.r.srcOffset;
    });
    for (size_t i = 0; i < v.size();) {
        const VkBuffer src = v[i].src, dst = v[i].dst;
        g_copy.clear();
        for (; i < v.size() && v[i].src == src && v[i].dst == dst; ++i) {
            const VkBufferCopy& r = v[i].r;
            if (!g_copy.empty()) {
                VkBufferCopy& l = g_copy.back();
                if (l.srcOffset + l.size == r.srcOffset && l.dstOffset + l.size == r.dstOffset) { l.size += r.size; continue; }
            }
            g_copy.push_back(r);
        }
        vkCmdCopyBuffer(g_r.pre, src, dst, static_cast<uint32_t>(g_copy.size()), g_copy.data());
        g_r.st.regions += static_cast<int64_t>(g_copy.size());
        g_r.st.cmds++;
    }
    b.srcStageMask = VK_PIPELINE_STAGE_2_COPY_BIT;
    b.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
    b.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    b.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
    vkCmdPipelineBarrier2(g_r.pre, &di);
    v.clear();
    g_r.st.build_ns += now_ns() - t0;
}

// Pages [p, q) of m, none of them current: gathered for the prologue (one region per import stride), then tracked (valid until the CPU
// writes one) or marked copied for this submission. False: nothing could be copied (no prologue or no import); the read goes to the pool.
bool copy_run(Mirror& m, uint64_t p, uint64_t q, int use) {
    if (!prologue()) { count_host(use, kWhyNoPrologue); return false; }
    const uint64_t spages = std::max<uint64_t>(1, m.pg->stride / kPageBytes);
    const size_t mark = g_r.pending.size();
    for (uint64_t a = p; a < q;) {
        const uint64_t b = std::min(q, (a / spages + 1) * spages);     // within one import of the pool
        uint64_t base = 0;
        const VkBuffer s = mirror_src(m, a, &base);
        if (!s) {
            g_r.pending.resize(mark);
            count_host(use, kWhyNoImport);
            return false;
        }
        g_r.pending.push_back(Pending{s, m.sbuf, VkBufferCopy{a * kPageBytes - base, a * kPageBytes, (b - a) * kPageBytes}});
        a = b;
    }
    g_r.st.runs += 1;
    // tracking: runs of pages that may be armed (not hot, not banned) are armed in one go while the budget lasts; the rest is for this
    // submission only (the next submission that reads them copies them again)
    const uint32_t now = presents_now();
    const uint8_t kind = static_cast<uint8_t>(1 + use % 3);
    for (uint64_t a = p; a < q;) {
        const bool hot = m.hot_until[static_cast<size_t>(a)] > now;
        const bool can_arm = !hot && !mem::ww::page_banned(m.ww, a);
        uint64_t b = a + 1;
        while (b < q && (m.hot_until[static_cast<size_t>(b)] > now) == hot && (!hot && !mem::ww::page_banned(m.ww, b)) == can_arm) ++b;
        const int64_t bytes = static_cast<int64_t>((b - a) * kPageBytes);
        if (can_arm && arm_in_budget() && arm_timed(m.ww, a, b - a)) {
            for (uint64_t i = a; i < b; ++i) {
                m.copied_at[static_cast<size_t>(i)] = now ? now : 1;
                m.res_use[static_cast<size_t>(i)] = kind;
            }
            m.st_copied += static_cast<int64_t>(b - a);
            g_r.st.tracked_bytes += bytes;
        } else {
            for (uint64_t i = a; i < b; ++i) m.res_sub[static_cast<size_t>(i)] = g_r.serial;
            g_r.st.once_bytes += bytes;
            if (hot) g_r.st.hot_once_bytes += bytes;
        }
        a = b;
    }
    return true;
}

// any page of [first, last] with a compute result newer in the copy (word by word)
bool any_new(const Mirror& m, uint64_t first, uint64_t last) {
    for (uint64_t w = first >> 6, we = last >> 6; w <= we; ++w) {
        uint64_t bits = m.gpu_new[static_cast<size_t>(w)].load(std::memory_order_acquire);
        if (!bits) continue;
        if (w == first >> 6) bits &= ~0ull << (first & 63);
        if (w == we && (last & 63) != 63) bits &= (2ull << (last & 63)) - 1;
        if (bits) return true;
    }
    return false;
}

// set the `used` bits of [first, last] (word by word)
void set_used(Mirror& m, uint64_t first, uint64_t last) {
    for (uint64_t w = first >> 6, we = last >> 6; w <= we; ++w) {
        uint64_t bits = ~0ull;
        if (w == first >> 6) bits &= ~0ull << (first & 63);
        if (w == we && (last & 63) != 63) bits &= (2ull << (last & 63)) - 1;
        m.used[static_cast<size_t>(w)] |= bits;
    }
}

void fill_out(const Mirror& m, uint64_t poff, uint64_t last, BufRef* out) {
    out->buffer = m.sbuf;
    out->offset = poff;
    out->avail = std::min<uint64_t>(m.pool_bytes, (gran_of(last) + 1ull) * kMirrorGranule) - poff;
}

bool resolve(PoolGpu* pg, MemoryPool* mp, uint64_t poff, uint64_t size, int use, BufRef* out) {
    if (g_r.failed) { count_host(use, kWhyFailed); return false; }
    if (!g_r.f) { count_host(use, kWhyNoSubmission); return false; }
    if (size > kMaxReadBytes) { count_host(use, kWhyTooLarge); return false; }
    Mirror* m = mirror_for(pg, mp);
    const uint64_t first = poff / kPageBytes, last = (poff + size - 1) / kPageBytes;
    if (!m || last >= m->npages) { count_host(use, kWhyNoCopy); return false; }
    if (!m->sparse) { count_host(use, kWhyNotSparse); return false; }
    // the memo: this range was made current earlier in this submission, no GPU write was recorded and no write fault happened since
    const uint64_t faults = mem::ww::faults();
    for (const Memo& e : g_r.memo)
        if (e.m == m && e.first <= first && last <= e.last && e.wepoch == g_r.wepoch && e.faults == faults) {
            fill_out(*m, poff, last, out);
            g_r.st.served[use % 3]++;
            g_r.st.memo_hits++;
            return true;
        }
    const int64_t t0 = now_ns();
    g_r.st.misses++;
    struct Timer {
        int64_t t0;
        ~Timer() { g_r.st.resolve_ns += now_ns() - t0; }
    } timer{t0};
    if (m->res_sub.empty()) {
        m->res_sub.assign(static_cast<size_t>(m->npages), 0);
        m->res_wsub.assign(static_cast<size_t>(m->npages), 0);
        m->res_use.assign(static_cast<size_t>(m->npages), 0);
    }
    const uint64_t S = g_r.serial;
    if (m->res_wserial == S)
        for (uint64_t p = first; p <= last; ++p)
            if (m->res_wsub[static_cast<size_t>(p)] == S) { count_host(use, kWhyGpuWritten); return false; }
    if (any_new(*m, first, last)) { count_host(use, kWhyCompute); return false; }
    for (uint32_t g = gran_of(first), ge = gran_of(last); g <= ge; ++g) {
        const uint8_t st = m->gstate[g];
        const bool had = st == kGranBound || st == kGranBinding || (st == kGranWanted && m->gmem[g].mem);
        if (!sparse_reserve(*m, g)) { count_host(use, kWhyNoMemory); return false; }
        if (!had) ++g_r.st.granules;
        if (st != kGranBound) {     // taken now, or an async batch still in flight: sparse_flush_sync waits for both
            g_r.reserved = true;
            g_r.taken.push_back({m, g});
        }
    }
    if (!mem::ww::all_valid(m->ww, first, last - first + 1)) {
        for (uint64_t p = first; p <= last;) {
            if (page_valid(*m, p) || m->res_sub[static_cast<size_t>(p)] == S) { ++p; continue; }
            uint64_t q = p + 1;
            while (q <= last && !page_valid(*m, q) && m->res_sub[static_cast<size_t>(q)] != S) ++q;
            if (!copy_run(*m, p, q, use)) return false;
            p = q;
        }
    }
    set_used(*m, first, last);
    fill_out(*m, poff, last, out);
    g_r.st.served[use % 3]++;
    // remembered with the fault count read before the pages were checked: a CPU write while they were makes the next read walk them again
    g_r.memo[g_r.memo_i++ % kMemoN] = Memo{m, first, last, g_r.wepoch, faults};
    return true;
}

}  // namespace

bool residency_on() { return mode().on; }
bool residency_wants_sparse() { return mode().sparse; }

uint64_t residency_cap_bytes() {
    const uint32_t now = presents_now();
    if (g_r.cap_at == now && g_r.cap) return g_r.cap;
    g_r.cap_at = now;
    const Mode& m = mode();
    const uint64_t reserve = std::max(kReserveMin, m.vram / kReserveDiv);
    uint64_t budget = 0, usage = 0;
    if (read_budget(&budget, &usage)) {
        g_r.headroom = budget > usage ? budget - usage : 0;
        g_r.cap = sparse_block_bytes() + (g_r.headroom > reserve ? g_r.headroom - reserve : 0);
    } else {
        g_r.cap = m.vram / 2;
    }
    return g_r.cap;
}

bool residency_read(PoolGpu* pg, MemoryPool* mp, uint64_t poff, uint64_t size, int use, BufRef* out) {
    return resolve(pg, mp, poff, size, use, out);
}

void residency_begin_submit(Frame& f) {
    g_r.f = &f;
    g_r.serial = f.serial;
    g_r.pre = VK_NULL_HANDLE;
    g_r.pre_tried = false;
    g_r.reserved = false;
    g_r.taken.clear();
    g_r.pending.clear();
    for (Memo& e : g_r.memo) e = Memo{};
    g_r.memo_i = 0;
}

void residency_end_submit(Frame& f) {
    if (g_r.f != &f) return;
    if (!g_r.lost && device().device_lost()) {     // the self-check counts it as a fallback (the session may still end normally)
        g_r.lost = true;
        detect_note_fallback("the Vulkan device was lost");
        NXLOG_W(kTag, "pool residency: the Vulkan device was lost while it ran (the detector's self-check counts this)");
    }
    write_prologue();
    if (g_r.reserved) {     // the draws recorded already read these granules: bound before this submission reaches the queue
        const int64_t t0 = now_ns();
        bool ok = sparse_flush_sync();
        const int64_t ns = now_ns() - t0;
        g_r.st.flushes++;
        g_r.st.flush_ns += ns;
        g_r.st.flush_max_ns = std::max(g_r.st.flush_max_ns, ns);
        for (const auto& [m, g] : g_r.taken)       // a granule left out of the batch (released meanwhile, or the batch failed) counts as failed too
            if (m->gstate[g] != kGranBound) ok = false;
        if (!ok) {
            g_r.st.flush_fail++;
            fail_submission(f.serial);
        }
    }
    g_r.taken.clear();
    g_r.f = nullptr;
    g_r.pre = VK_NULL_HANDLE;
    log_period();
}

void residency_note_gpu_write(Mirror& m, uint64_t first, uint64_t last) {
    if (m.res_wsub.empty() || !g_r.f) return;
    ++g_r.wepoch;
    m.res_wserial = g_r.serial;
    for (uint64_t p = first; p <= last && p < m.npages; ++p) {
        m.res_wsub[static_cast<size_t>(p)] = g_r.serial;
        m.res_sub[static_cast<size_t>(p)] = 0;
    }
}

// The three numbers are chosen, not measured.
ResidencyHotRule residency_hot_rule() {
    return {
        .gap = 75,      // the slowest rewrite rhythm seen in the logs is 60 presents, plus a quarter for uneven frames
        .hits = 3,      // two rewrites can be a load filling a page in parts; the third is a rhythm
        .hold = 1200,   // 20 s at 60 presents a second: even a page rewritten every 60 presents then faults about 1 time in 8
    };
}

void residency_note_rewrite(const Mirror& m, uint64_t page, uint32_t age) {
    const int k = m.res_use.empty() ? 0 : m.res_use[static_cast<size_t>(page)] & 3;
    g_r.st.rewrites[k][age <= 4 ? 0 : age <= residency_hot_rule().gap ? 1 : 2]++;
}

void residency_note_hot(const Mirror& m, uint64_t page) {
    const int k = m.res_use.empty() ? 0 : m.res_use[static_cast<size_t>(page)] & 3;
    g_r.st.went_hot[k]++;
}

}  // namespace pool_detail
}  // namespace nxrt::nvn::be::gpu
