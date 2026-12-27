// SPDX-License-Identifier: GPL-3.0-or-later
// nvn_pipeline_retry.cpp: when pipelines that failed for lack of memory are tried again (nvn_pipeline_retry.h).
#include "nvn_pipeline_retry.h"

#include <atomic>

#include "nvn_gpu_pool_internal.h"
#include "nxrt/log.h"

namespace nxrt::nvn::be::gpu {
namespace {
constexpr const char* kTag = "nvn.pipe";
constexpr uint32_t kFirstWait = 60, kRounds = 8;
std::atomic<uint32_t> g_round{0}, g_short_at{0}, g_failed{0};
std::atomic<bool> g_short{false};
using pool_detail::presents_now;
}  // namespace

void pipeline_result(VkResult r) {
    if (r != VK_ERROR_OUT_OF_DEVICE_MEMORY && r != VK_ERROR_OUT_OF_HOST_MEMORY) return;
    g_failed.fetch_add(1, std::memory_order_relaxed);
    if (g_round.load(std::memory_order_relaxed) >= kRounds) return;
    g_short_at.store(presents_now(), std::memory_order_relaxed);
    g_short.store(true, std::memory_order_release);
}

uint32_t pipeline_retry_round() {
    const uint32_t round = g_round.load(std::memory_order_acquire);
    if (!g_short.load(std::memory_order_acquire)) return round;
    if (presents_now() - g_short_at.load(std::memory_order_relaxed) < kFirstWait << round) return round;
    if (!g_short.exchange(false, std::memory_order_acq_rel)) return g_round.load(std::memory_order_acquire);
    const uint32_t next = g_round.fetch_add(1, std::memory_order_acq_rel) + 1;
    NXLOG_I(kTag, "%u pipelines failed for lack of memory so far: tried again when a draw needs them (round %u of %u)",
            g_failed.load(std::memory_order_relaxed), next, kRounds);
    return next;
}

}  // namespace nxrt::nvn::be::gpu
