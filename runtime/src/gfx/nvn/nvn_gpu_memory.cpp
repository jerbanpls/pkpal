// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
// The graphics memory by what it is for, one log line every 30 s, and which of the game's textures no draw has used for a while.
// Everything is counted as it changes (vk_gauge_kind_bytes, texture_used); the line only reads the counters. Render thread.
#include <chrono>

#include "nxrt/gfx.h"
#include "nxrt/log.h"
#include "nvn_gpu_internal.h"
#include "nvn_gpu_texture_internal.h"
#include "vk_gauges.h"

namespace nxrt::nvn::be::gpu {

uint32_t g_texture_window = 1;

namespace {

constexpr std::chrono::seconds kWindow{30};

// The game's textures by the window of their last use: this one, the one before, any earlier one.
struct Use {
    int64_t count = 0, bytes = 0;
};
Use g_now, g_before, g_earlier;

Use& use_of(uint32_t window) { return window == g_texture_window ? g_now : window + 1 == g_texture_window ? g_before : g_earlier; }

// What the swapchain's images take when nothing compresses them: the system allocates them, not the runtime.
int64_t swapchain_bytes() {
    const gfx::Renderer* const r = renderer();
    if (!r || r->headless()) return 0;
    const VkExtent2D e = r->extent();
    return int64_t{e.width} * e.height * (r->format() == VK_FORMAT_R16G16B16A16_SFLOAT ? 8 : 4) * r->image_count();
}

void report() {
    using gfx::MemoryKind;
    const auto mib = [](int64_t bytes) { return static_cast<long long>(bytes >> 20); };
    const auto kind = [&mib](MemoryKind k) { return mib(vk_gauge_kind_bytes(k).get()); };
    const gfx::Device::MemoryStats m = device().memory_stats();
    NXLOG_I("nvn.gpu", "graphics memory: %lld MiB in %llu blocks: textures %lld, unpacked textures %lld, picture buffers %lld, shadow maps %lld, upload %lld, "
                       "pool copies %lld, other %lld, spare room %lld; beside them: game memory shared with the GPU %lld, swapchain about %lld, %lld descriptor pools",
            mib(static_cast<int64_t>(m.block_bytes)), static_cast<unsigned long long>(m.blocks), kind(MemoryKind::Texture), kind(MemoryKind::TextureUnpacked),
            kind(MemoryKind::Picture), kind(MemoryKind::ShadowMap), kind(MemoryKind::Upload), kind(MemoryKind::PoolCopy), kind(MemoryKind::Other),
            mib(static_cast<int64_t>(m.block_bytes - m.bytes)), mib(vk_gauge_memory_bytes().get()), mib(swapchain_bytes()),
            static_cast<long long>(vk_gauge_descriptor_pools().get()));
    // g_earlier: last used before the window that began 60 s ago
    NXLOG_I("nvn.gpu", "graphics memory: textures no draw used for 60 s or more: %lld of %lld, %lld of %lld MiB", static_cast<long long>(g_earlier.count),
            static_cast<long long>(g_now.count + g_before.count + g_earlier.count), mib(g_earlier.bytes), mib(g_now.bytes + g_before.bytes + g_earlier.bytes));
}

}  // namespace

void texture_use_end(TexGpu& g) {
    if (!g.used_window) return;
    Use& u = use_of(g.used_window);
    --u.count;
    u.bytes -= g.used_bytes;
    g.used_window = 0;
}

void texture_used_in_new_window(TexGpu& g) {
    texture_use_end(g);
    if (g.img.kind != gfx::MemoryKind::Texture && g.img.kind != gfx::MemoryKind::TextureUnpacked) return;
    g.used_window = g_texture_window;
    g.used_bytes = static_cast<int64_t>(device().image_bytes(g.img));
    ++g_now.count;
    g_now.bytes += g.used_bytes;
}

void memory_report_tick() {
    static auto next = std::chrono::steady_clock::now() + kWindow;
    const auto now = std::chrono::steady_clock::now();
    if (now < next) return;
    next = now + kWindow;
    report();
    g_earlier.count += g_before.count;
    g_earlier.bytes += g_before.bytes;
    g_before = g_now;
    g_now = Use{};
    ++g_texture_window;
}

}  // namespace nxrt::nvn::be::gpu
