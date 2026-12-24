// SPDX-License-Identifier: GPL-3.0-or-later
// The submission slots' upload memory: the size of their rings ([nvn] upload_slot_kb), the stock of large buffers for what does not fit in
// one, buffer usage, and the use and overflow statistics in the log. The slots and their rings live in nvn_gpu.cpp.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <vector>

#include "nxrt/config.h"
#include "nxrt/log.h"
#include "nxrt/platform_facts.h"
#include "nvn_gpu_internal.h"

namespace nxrt::nvn::be::gpu {
namespace {

constexpr const char* kTag = "nvn.gpu";

std::atomic<uint64_t> g_up_peak{0}, g_up_resets{0}, g_up_over{0}, g_up_over_ns{0};
std::atomic<uint64_t> g_up_hist[33];   // upload bytes a submission used, in 256 KiB buckets (32 = 8 MiB or more)

// Large buffers no submission uses now (render thread). A few are kept: the game fills about one a frame, and each is free again when its
// submission's slot comes round.
constexpr size_t kLargeKept = 4;
std::vector<gfx::Buffer> g_large_free;
uint64_t g_large_made = 0, g_large_taken = 0, g_large_live = 0;

// Every 5000 submissions: the distribution of ring use per submission (p50/p90/p99/max, and how many would not fit 2/3/4/6 MiB), and the
// overflow cost since the last line (uploads that took a staging buffer, and the CPU ms spent making them).
void upload_ring_report() {
    static uint64_t last_over = 0, last_ns = 0;
    static auto last_t = std::chrono::steady_clock::now();
    uint64_t h[33], n = 0;
    for (int i = 0; i < 33; ++i) n += (h[i] = g_up_hist[i].load(std::memory_order_relaxed));
    if (!n) return;
    auto pct = [&](double q) { uint64_t a = 0; for (int i = 0; i < 33; ++i) { a += h[i]; if (a >= q * n) return (i + 1) * 256; } return 33 * 256; };
    auto over = [&](int kib) { uint64_t a = 0; for (int i = kib / 256; i < 33; ++i) a += h[i]; return 100.0 * a / n; };
    const auto now = std::chrono::steady_clock::now();
    const double secs = std::max(1e-3, std::chrono::duration<double>(now - last_t).count());
    const uint64_t ov = g_up_over.load(), ns = g_up_over_ns.load();
    NXLOG_I(kTag, "upload rings: per submission p50 <%d KiB, p90 <%d, p99 <%d, max %llu KiB; over 2/3/4/6 MiB: %.2f/%.2f/%.2f/%.3f %% of %llu; "
                  "ring %llu KiB: %.1f staging uploads/s, %.2f ms/s making them; large buffers of %llu MiB: %llu taken, %llu made, %llu now",
            pct(.5), pct(.9), pct(.99), static_cast<unsigned long long>(g_up_peak.load() >> 10), over(2048), over(3072), over(4096), over(6144),
            static_cast<unsigned long long>(n), static_cast<unsigned long long>(upload_ring_bytes() >> 10), (ov - last_over) / secs, (ns - last_ns) / 1e6 / secs,
            static_cast<unsigned long long>(kUploadLarge >> 20), static_cast<unsigned long long>(g_large_taken), static_cast<unsigned long long>(g_large_made),
            static_cast<unsigned long long>(g_large_live));
    last_over = ov; last_ns = ns; last_t = now;
}

}  // namespace

// Per slot. [nvn] upload_slot_kb (64..8192; default 512 on a phone, 8192 elsewhere): 36 slots x 8 MiB hold 288 MiB, and on a phone that is
// the game's own memory. More than nine in ten submissions use less than 256 KiB. An upload that does not fit goes into a large buffer.
VkDeviceSize upload_ring_bytes() {
    static const VkDeviceSize b = static_cast<VkDeviceSize>(std::clamp<int64_t>(nxrt::config_get_int("nvn", "upload_slot_kb", facts::kPhone ? 512 : 8192), 64, 8192)) << 10;
    return b;
}

VkBufferUsageFlags upload_ring_usage() {
    return VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT |
           VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT |   // quad_args_gpu: indexed indirect arguments a dispatch writes
           (facts::kPhone ? VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT : 0u);           // phones: copies of texel buffers at an offset the GPU cannot view
}

gfx::Buffer upload_large_take() {
    ++g_large_taken;
    gfx::Buffer b;
    if (!g_large_free.empty()) {
        b = g_large_free.back();
        g_large_free.pop_back();
    } else if (device().create_buffer(kUploadLarge, upload_ring_usage(), gfx::MemoryUse::Upload, &b, "nvn upload large") == VK_SUCCESS) {
        ++g_large_made;
        ++g_large_live;
    }
    return b;
}

void upload_large_give(gfx::Buffer b) {
    g_large_free.push_back(b);
    if (g_large_free.size() > kLargeKept) upload_large_trim(kLargeKept);
}

void upload_large_trim(size_t keep) {
    for (; g_large_free.size() > keep; --g_large_live) {
        device().destroy_buffer(g_large_free.back());
        g_large_free.pop_back();
    }
}

void upload_ring_note(VkDeviceSize used) {
    if (used > g_up_peak.load(std::memory_order_relaxed)) g_up_peak.store(used, std::memory_order_relaxed);
    g_up_hist[std::min<uint64_t>(32, used >> 18)].fetch_add(1, std::memory_order_relaxed);
    if ((g_up_resets.fetch_add(1, std::memory_order_relaxed) % 5000) == 4999) upload_ring_report();
}

void upload_ring_overflow_begin() { g_up_over.fetch_add(1, std::memory_order_relaxed); }

void upload_ring_overflow_end(uint64_t ns) { g_up_over_ns.fetch_add(ns, std::memory_order_relaxed); }

}  // namespace nxrt::nvn::be::gpu
