// SPDX-License-Identifier: GPL-3.0-or-later
// Vulkan device layer (declarations in include/nxrt/gfx.h): instance + validation, GPU choice, logical device, VMA, image-format
// checks, buffers, one-shot submits.
// Ideas taken from SuperMarioWonderRecomp (MIT) docs/nvn/DEBUG-2.md #69 (ASTC on NVIDIA desktop) and #70 (iGPU listed first):
// the checks and the GPU rule are written from scratch, see docs/S4b.md.
#ifdef _WIN32
#include <windows.h>
#endif
#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <chrono>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <tuple>

#include "nxrt/config.h"
#include "nxrt/gauge.h"
#include "nxrt/memguard.h"
#include "nxrt/gfx.h"
#include "nxrt/log.h"
#include "nxrt/platform.h"
#include "nxrt/present_timing.h"
#include "nxrt/text.h"
#include "../os/os_android_vkdriver.h"
#include "vk_gauges.h"
#include "vk_perf_facts.h"
#include "extras/framegen.h"
#include "extras/temporal.h"
#include "vk_work_track.h"   // the replay's record of GPU work since its last full barrier
#if defined(__APPLE__)
#include <dlfcn.h>
#include <vulkan/vulkan_beta.h>   // VK_KHR_portability_subset's structs (MoltenVK), for the log line only
#endif

#include <vk_mem_alloc.h>

namespace nxrt {
namespace {
bool create_window_surface(VkInstance instance, uint64_t* out) {
#ifdef _WIN32
    // SDL normally calls the OS Vulkan loader directly. DLSS-G needs Streamline to observe
    // vkCreateWin32SurfaceKHR and associate this exact surface with the SDL window.
    if (extras::settings().upscale.frame_generation && extras::temporal_dlss_started()) {
        VkWin32SurfaceCreateInfoKHR ci{VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR};
        ci.hwnd = static_cast<HWND>(platform::native_hwnd());
        ci.hinstance = reinterpret_cast<HINSTANCE>(GetWindowLongPtrW(ci.hwnd, GWLP_HINSTANCE));
        auto create = reinterpret_cast<PFN_vkCreateWin32SurfaceKHR>(vkGetInstanceProcAddr(instance, "vkCreateWin32SurfaceKHR"));
        VkSurfaceKHR surface{};
        if (!ci.hwnd || !create || create(instance, &ci, nullptr, &surface) != VK_SUCCESS) return false;
        *out = reinterpret_cast<uint64_t>(surface);
        return true;
    }
#endif
    return platform::create_vulkan_surface(instance, out);
}
void destroy_window_surface(VkInstance instance, uint64_t surface) {
#ifdef _WIN32
    if (extras::temporal_dlss_started()) {
        vkDestroySurfaceKHR(instance, reinterpret_cast<VkSurfaceKHR>(surface), nullptr);
        return;
    }
#endif
    platform::destroy_vulkan_surface(instance, surface);
}
} // namespace

// ---- live-object gauges (declared in vk_gauges.h) -------------------------------------------------------------------------------
nxrt::GaugeCounter& vk_gauge_images() { static nxrt::GaugeCounter g("vk.images"); return g; }
nxrt::GaugeCounter& vk_gauge_image_views() { static nxrt::GaugeCounter g("vk.image_views"); return g; }
nxrt::GaugeCounter& vk_gauge_buffers() { static nxrt::GaugeCounter g("vk.buffers"); return g; }
nxrt::GaugeCounter& vk_gauge_samplers() { static nxrt::GaugeCounter g("vk.samplers"); return g; }
nxrt::GaugeCounter& vk_gauge_shader_modules() { static nxrt::GaugeCounter g("vk.shader_modules"); return g; }
nxrt::GaugeCounter& vk_gauge_pipelines() { static nxrt::GaugeCounter g("vk.pipelines"); return g; }
nxrt::GaugeCounter& vk_gauge_pipeline_layouts() { static nxrt::GaugeCounter g("vk.pipeline_layouts"); return g; }
nxrt::GaugeCounter& vk_gauge_descriptor_set_layouts() { static nxrt::GaugeCounter g("vk.descriptor_set_layouts"); return g; }
nxrt::GaugeCounter& vk_gauge_descriptor_pools() { static nxrt::GaugeCounter g("vk.descriptor_pools"); return g; }
nxrt::GaugeCounter& vk_gauge_descriptor_sets() { static nxrt::GaugeCounter g("vk.descriptor_sets"); return g; }
nxrt::GaugeCounter& vk_gauge_command_pools() { static nxrt::GaugeCounter g("vk.command_pools"); return g; }
nxrt::GaugeCounter& vk_gauge_command_buffers() { static nxrt::GaugeCounter g("vk.command_buffers"); return g; }
nxrt::GaugeCounter& vk_gauge_fences() { static nxrt::GaugeCounter g("vk.fences"); return g; }
nxrt::GaugeCounter& vk_gauge_semaphores() { static nxrt::GaugeCounter g("vk.semaphores"); return g; }
nxrt::GaugeCounter& vk_gauge_query_pools() { static nxrt::GaugeCounter g("vk.query_pools"); return g; }
nxrt::GaugeCounter& vk_gauge_swapchains() { static nxrt::GaugeCounter g("vk.swapchains"); return g; }
nxrt::GaugeCounter& vk_gauge_memory_allocs() { static nxrt::GaugeCounter g("vk.memory_allocs"); return g; }
nxrt::GaugeCounter& vk_gauge_memory_bytes() { static nxrt::GaugeCounter g("vk.memory_bytes"); return g; }
nxrt::GaugeCounter& vk_gauge_kind_bytes(gfx::MemoryKind kind) {
    static nxrt::GaugeCounter g[static_cast<size_t>(gfx::MemoryKind::kCount)] = {   // in MemoryKind's order
        nxrt::GaugeCounter("vk.bytes.picture"), nxrt::GaugeCounter("vk.bytes.texture"), nxrt::GaugeCounter("vk.bytes.texture_unpacked"),
        nxrt::GaugeCounter("vk.bytes.shadow_map"), nxrt::GaugeCounter("vk.bytes.upload"), nxrt::GaugeCounter("vk.bytes.pool_copy"),
        nxrt::GaugeCounter("vk.bytes.other")};
    return g[static_cast<size_t>(kind)];
}

}  // namespace nxrt

namespace nxrt::gfx {

namespace {

constexpr const char* kTag = "gfx";
constexpr const char* kValidationLayer = "VK_LAYER_KHRONOS_validation";

using text::lower;

// What a portability driver (MoltenVK) cannot do. Using one of these anyway is undefined, not an error, and is the lead for
// materials that only flash on a Mac (glass, a hammer's sheen: Discord report, M4): the next macOS log names them.
void log_portability_subset(VkPhysicalDevice pd) {
#if defined(__APPLE__)
    // the sTypes are in vulkan_core.h only behind VK_ENABLE_BETA_EXTENSIONS: the registry's values, spelled out
    VkPhysicalDevicePortabilitySubsetFeaturesKHR f = {static_cast<VkStructureType>(1000163000)};
    VkPhysicalDeviceFeatures2 f2 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &f};
    vkGetPhysicalDeviceFeatures2(pd, &f2);
    VkPhysicalDevicePortabilitySubsetPropertiesKHR p = {static_cast<VkStructureType>(1000163001)};
    VkPhysicalDeviceProperties2 p2 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &p};
    vkGetPhysicalDeviceProperties2(pd, &p2);
    std::string missing;
    const auto need = [&missing](VkBool32 have, const char* name) {
        if (!have) missing += missing.empty() ? name : std::string(", ") + name;
    };
    need(f.constantAlphaColorBlendFactors, "constantAlphaColorBlendFactors");
    need(f.events, "events");
    need(f.imageViewFormatReinterpretation, "imageViewFormatReinterpretation");
    need(f.imageViewFormatSwizzle, "imageViewFormatSwizzle");
    need(f.imageView2DOn3DImage, "imageView2DOn3DImage");
    need(f.multisampleArrayImage, "multisampleArrayImage");
    need(f.mutableComparisonSamplers, "mutableComparisonSamplers");
    need(f.pointPolygons, "pointPolygons");
    need(f.samplerMipLodBias, "samplerMipLodBias");
    need(f.separateStencilMaskRef, "separateStencilMaskRef");
    need(f.shaderSampleRateInterpolationFunctions, "shaderSampleRateInterpolationFunctions");
    need(f.tessellationIsolines, "tessellationIsolines");
    need(f.tessellationPointMode, "tessellationPointMode");
    need(f.triangleFans, "triangleFans");
    need(f.vertexAttributeAccessBeyondStride, "vertexAttributeAccessBeyondStride");
    NXLOG_I(kTag, "portability subset: missing %s; vertex binding stride alignment %u", missing.empty() ? "nothing" : missing.c_str(),
            p.minVertexInputBindingStrideAlignment);
#else
    (void)pd;
#endif
}

const char* type_name(int t) {
    static const char* const names[] = {"other", "integrated", "discrete", "virtual", "cpu"};
    return t >= 0 && t <= 4 ? names[t] : "?";
}

// Higher is better: discrete, integrated, virtual, other, cpu.
int type_rank(int t) {
    switch (t) {
        case 2: return 4;
        case 1: return 3;
        case 3: return 2;
        case 0: return 1;
        default: return 0;
    }
}

size_t best_of_rank(const std::vector<GpuCandidate>& g) {
    size_t best = 0;
    for (size_t i = 1; i < g.size(); ++i) {
        const int ri = type_rank(g[i].type), rb = type_rank(g[best].type);
        if (ri > rb || (ri == rb && g[i].vram_bytes > g[best].vram_bytes)) best = i;
    }
    return best;
}

size_t first_of_type(const std::vector<GpuCandidate>& g, int type) {
    size_t best = SIZE_MAX;
    for (size_t i = 0; i < g.size(); ++i)
        if (g[i].type == type && (best == SIZE_MAX || g[i].vram_bytes > g[best].vram_bytes)) best = i;
    return best;
}

bool is_bc(VkFormat f) { return f >= VK_FORMAT_BC1_RGB_UNORM_BLOCK && f <= VK_FORMAT_BC7_SRGB_BLOCK; }
bool is_etc2(VkFormat f) { return f >= VK_FORMAT_ETC2_R8G8B8_UNORM_BLOCK && f <= VK_FORMAT_EAC_R11G11_SNORM_BLOCK; }
bool is_astc(VkFormat f) {
    return (f >= VK_FORMAT_ASTC_4x4_UNORM_BLOCK && f <= VK_FORMAT_ASTC_12x12_SRGB_BLOCK) ||
           (f >= VK_FORMAT_ASTC_4x4_SFLOAT_BLOCK && f <= VK_FORMAT_ASTC_12x12_SFLOAT_BLOCK);
}

VkImageAspectFlags aspect_of(VkFormat f) {
    switch (f) {
        case VK_FORMAT_D16_UNORM:
        case VK_FORMAT_X8_D24_UNORM_PACK32:
        case VK_FORMAT_D32_SFLOAT: return VK_IMAGE_ASPECT_DEPTH_BIT;
        case VK_FORMAT_S8_UINT: return VK_IMAGE_ASPECT_STENCIL_BIT;
        case VK_FORMAT_D16_UNORM_S8_UINT:
        case VK_FORMAT_D24_UNORM_S8_UINT:
        case VK_FORMAT_D32_SFLOAT_S8_UINT: return VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
        default: return VK_IMAGE_ASPECT_COLOR_BIT;
    }
}

VKAPI_ATTR VkBool32 VKAPI_CALL debug_callback(VkDebugUtilsMessageSeverityFlagBitsEXT severity, VkDebugUtilsMessageTypeFlagsEXT type,
                                              const VkDebugUtilsMessengerCallbackDataEXT* data, void* user);

}  // namespace

// ---- GPU rule ---------------------------------------------------------------------------------------------------------
size_t pick_gpu(const std::vector<GpuCandidate>& gpus, const char* want, bool* matched) {
    if (matched) *matched = true;
    if (gpus.empty()) return 0;
    const size_t fallback = best_of_rank(gpus);
    const std::string w = want ? lower(want) : "";
    if (w.empty()) return fallback;
    size_t k = SIZE_MAX;
    if (w == "discrete") {
        k = first_of_type(gpus, 2);
    } else if (w == "integrated") {
        k = first_of_type(gpus, 1);
    } else if (w.size() <= 2 && std::isdigit(static_cast<unsigned char>(w[0]))) {   // an index; "3080" is a name part
        char* end = nullptr;
        const unsigned long n = std::strtoul(w.c_str(), &end, 10);
        if (end && !*end && n < gpus.size()) k = static_cast<size_t>(n);
    } else {
        for (size_t i = 0; i < gpus.size() && k == SIZE_MAX; ++i)
            if (lower(gpus[i].name).find(w) != std::string::npos) k = i;
    }
    if (k != SIZE_MAX) return k;
    if (matched) *matched = false;
    return fallback;
}

// ---- private state ----------------------------------------------------------------------------------------------------
struct Device::Impl {
    // for a failed start (Device::create): the Vulkan layers on this system but our own, and whether the instance or the device was refused
    std::string layers;
    bool refused = false;

    // validation counters (written from any thread by the layer callback)
    std::atomic<uint64_t> errors{0}, warnings{0}, infos{0}, verbose{0};
    std::mutex first_error_mu;
    std::string first_error;

    // image-format cache
    struct Key {
        VkFormat format; VkImageType type; VkImageTiling tiling; VkImageUsageFlags usage; VkImageCreateFlags flags;
        bool operator<(const Key& o) const {
            return std::tie(format, type, tiling, usage, flags) < std::tie(o.format, o.type, o.tiling, o.usage, o.flags);
        }
    };
    struct Val { VkResult result; VkImageFormatProperties props; };
    std::mutex fmt_mu;
    std::map<Key, Val> fmt_cache;
    std::atomic<uint64_t> fmt_checks{0}, fmt_hits{0}, fmt_rejected{0};

    // one-shot submits
    std::mutex once_mu;
    VkCommandPool once_pool = VK_NULL_HANDLE;
    VkFence once_fence = VK_NULL_HANDLE;

    // MemoryUse::Shadow buffers: blocks of their own ([gfx] shadow_block_mb, create_buffer)
    std::mutex shadow_mu;
    VmaPool shadow_pool = VK_NULL_HANDLE;
    VkDeviceSize shadow_block = 0;
    bool shadow_tried = false;

    // What each GPU checkpoint stands for, by its number (record_checkpoint, report_lost). Any thread puts, one may get at the same time.
    struct CheckpointRing {
        struct Work {
            char shader[2][16];   // not terminated; all zero: none
            uint32_t a, b, c;
            Checkpoint kind;
            bool indirect;
            uint16_t unused;
        };
        // Chosen, not measured: three frames in flight of about 20,000 draws and dispatches each, 64 bytes a slot (4 MiB).
        static constexpr uint64_t kSlots = 1 << 16;
        static constexpr size_t kWords = sizeof(Work) / sizeof(uint64_t);
        struct alignas(64) Slot {
            std::atomic<uint64_t> stamp{0};   // twice the number of the work it holds; odd while that is being written
            std::atomic<uint64_t> words[kWords] = {};
        };
        static_assert(sizeof(Work) % sizeof(uint64_t) == 0 && sizeof(Slot) == 64);

        inline static std::atomic<uint64_t> last{0};   // the number given last, for the whole process
        std::vector<Slot> slots = std::vector<Slot>(kSlots);

        uint64_t put(const Work& work) {
            const uint64_t n = last.fetch_add(1, std::memory_order_relaxed) + 1;
            Slot& s = slots[n % kSlots];
            // Two threads meet in a slot only when one is a whole ring behind: the slot stays with whoever has it, or with the newer work.
            uint64_t held = s.stamp.load(std::memory_order_relaxed);
            if ((held & 1) || held > 2 * n || !s.stamp.compare_exchange_strong(held, 2 * n + 1, std::memory_order_acquire, std::memory_order_relaxed)) return n;
            uint64_t words[kWords];
            std::memcpy(words, &work, sizeof work);
            // release: a reader that sees one of these words also sees the odd stamp
            for (size_t i = 0; i < kWords; ++i) s.words[i].store(words[i], std::memory_order_release);
            s.stamp.store(2 * n, std::memory_order_release);
            return n;
        }
        bool get(uint64_t n, Work* work) const {   // false: no longer kept
            const Slot& s = slots[n % kSlots];
            if (s.stamp.load(std::memory_order_acquire) != 2 * n) return false;
            uint64_t words[kWords];
            for (size_t i = 0; i < kWords; ++i) words[i] = s.words[i].load(std::memory_order_acquire);
            if (s.stamp.load(std::memory_order_relaxed) != 2 * n) return false;
            std::memcpy(work, words, sizeof words);
            return true;
        }
    };
    std::unique_ptr<CheckpointRing> checkpoints;   // null: the extension is off
};

namespace {
VKAPI_ATTR VkBool32 VKAPI_CALL debug_callback(VkDebugUtilsMessageSeverityFlagBitsEXT severity, VkDebugUtilsMessageTypeFlagsEXT type,
                                              const VkDebugUtilsMessengerCallbackDataEXT* data, void* user) {
    auto* impl = static_cast<Device::Impl*>(user);
    const char* id = data && data->pMessageIdName ? data->pMessageIdName : "";
    const char* msg = data && data->pMessage ? data->pMessage : "";
    if (std::strncmp(id, "Loader Message", 14) == 0) {   // the loader's own chatter (duplicate layer manifests of overlay tools, ...)
        impl->infos.fetch_add(1);
        NXLOG_D("vulkan", "%s: %s", id, msg);
        return VK_FALSE;
    }
    // A known false positive of the validation layers: for a geometry shader they add the input (gl_in) and the output ClipDistance /
    // CullDistance arrays together, while the limit applies to each separately (KhronosGroup/Vulkan-ValidationLayers#13414). The
    // translated geometry shaders declare 7 + 1 per block, the 8 the device allows.
    if (std::strcmp(id, "VUID-RuntimeSpirv-maxCombinedClipAndCullDistances-00710") == 0 && std::strstr(msg, "VK_SHADER_STAGE_GEOMETRY_BIT")) {
        impl->infos.fetch_add(1);
        NXLOG_D("vulkan", "filtered (validation layers #13414): %s", msg);
        return VK_FALSE;
    }
    if (severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT) {
        if (impl->errors.fetch_add(1) == 0) {
            std::lock_guard<std::mutex> lk(impl->first_error_mu);
            impl->first_error = std::string(id) + ": " + msg;
        }
        NXLOG_E("vulkan", "%s: %s", id, msg);
    } else if (severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT) {
        impl->warnings.fetch_add(1);
        NXLOG_W("vulkan", "%s: %s", id, msg);
    } else if (severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_INFO_BIT_EXT) {
        impl->infos.fetch_add(1);
        NXLOG_D("vulkan", "%s: %s", id, msg);
    } else {
        impl->verbose.fetch_add(1);
    }
    return VK_FALSE;
}

// ---- VMA gauges (vma.*): read on the sampler thread every 10 s. Registered after vmaCreateAllocator, unregistered in ~Device before
// the allocator is destroyed. vmaCalculateStatistics walks the whole allocator, so one result is shared for 1 s (the four
// statistics gauges are read back to back in one sampler pass).
struct VmaStatsCache {
    std::mutex m;
    std::chrono::steady_clock::time_point at{};
    bool valid = false;
    VmaTotalStatistics st{};
};

VmaTotalStatistics vma_totals(VmaAllocator a, VmaStatsCache& c) {
    std::lock_guard<std::mutex> lk(c.m);
    const auto now = std::chrono::steady_clock::now();
    if (!c.valid || now - c.at > std::chrono::seconds(1)) {
        vmaCalculateStatistics(a, &c.st);
        c.at = now;
        c.valid = true;
    }
    return c.st;
}

// The device-local heap with the most memory (the one the budget gauges describe).
uint32_t device_local_heap(VmaAllocator a) {
    const VkPhysicalDeviceMemoryProperties* mp = nullptr;
    vmaGetMemoryProperties(a, &mp);
    uint32_t best = 0;
    VkDeviceSize best_size = 0;
    for (uint32_t i = 0; mp && i < mp->memoryHeapCount; ++i) {
        if ((mp->memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) && mp->memoryHeaps[i].size > best_size) {
            best = i;
            best_size = mp->memoryHeaps[i].size;
        }
    }
    return best;
}

std::mutex g_guard_mu;                 // the memguard thread reads these through gpu_bytes_for_guard; the device destructor clears them
VmaAllocator g_guard_vma = nullptr;
int g_guard_heap = -1;                 // -1: nothing to subtract
uint64_t gpu_bytes_for_guard() {      // the device's dedicated memory in use by this process, for the memory guard (nxrt/memguard.h)
    // Held across the query: unregister_vma_gauges takes the same lock before the allocator is destroyed.
    std::lock_guard<std::mutex> lk(g_guard_mu);
    if (!g_guard_vma || g_guard_heap < 0) return 0;
    VmaBudget b[VK_MAX_MEMORY_HEAPS] = {};
    vmaGetHeapBudgets(g_guard_vma, b);
    return static_cast<uint64_t>(b[g_guard_heap].usage);
}

void register_vma_gauges(VmaAllocator a, VkPhysicalDeviceType type) {
    const uint32_t heap = device_local_heap(a);
    {
        const VkPhysicalDeviceMemoryProperties* mp = nullptr;
        vmaGetMemoryProperties(a, &mp);
        std::lock_guard<std::mutex> lk(g_guard_mu);
        g_guard_heap = mp ? vk_guard_discount_heap(*mp, type) : -1;
        g_guard_vma = a;
    }
    nxrt::memguard_set_discount(&gpu_bytes_for_guard);
    auto cache = std::make_shared<VmaStatsCache>();
    nxrt::gauge_register("vma.device_usage_mb", [a, heap] {
        VmaBudget b[VK_MAX_MEMORY_HEAPS] = {};
        vmaGetHeapBudgets(a, b);
        return static_cast<int64_t>(b[heap].usage >> 20);
    });
    nxrt::gauge_register("vma.device_budget_mb", [a, heap] {
        VmaBudget b[VK_MAX_MEMORY_HEAPS] = {};
        vmaGetHeapBudgets(a, b);
        return static_cast<int64_t>(b[heap].budget >> 20);
    });
    nxrt::gauge_register("vma.alloc_count", [a, cache] { return static_cast<int64_t>(vma_totals(a, *cache).total.statistics.allocationCount); });
    nxrt::gauge_register("vma.alloc_mb", [a, cache] { return static_cast<int64_t>(vma_totals(a, *cache).total.statistics.allocationBytes >> 20); });
    nxrt::gauge_register("vma.block_count", [a, cache] { return static_cast<int64_t>(vma_totals(a, *cache).total.statistics.blockCount); });
    nxrt::gauge_register("vk.vma_blocks", [a, cache] { return static_cast<int64_t>(vma_totals(a, *cache).total.statistics.blockCount); });   // WP01: same count, named with vk.memory_allocs
    nxrt::gauge_register("vma.block_mb", [a, cache] { return static_cast<int64_t>(vma_totals(a, *cache).total.statistics.blockBytes >> 20); });
}

void unregister_vma_gauges() {
    nxrt::memguard_set_discount(nullptr);
    {
        std::lock_guard<std::mutex> lk(g_guard_mu);   // waits for a guard read in flight; later reads see a null allocator
        g_guard_vma = nullptr;
        g_guard_heap = -1;
    }
    const char* const names[] = {"vma.device_usage_mb", "vma.device_budget_mb", "vma.alloc_count", "vma.alloc_mb", "vma.block_count", "vma.block_mb", "vk.vma_blocks"};
    for (const char* n : names) nxrt::gauge_unregister(n);
}

}  // namespace

// The heap whose usage the memory guard subtracts from the process commit, or -1. WDDM charges the video memory a process allocates to its
// commit, but only dedicated memory: on a discrete GPU that is the largest device-local heap. On an integrated GPU the device-local heap is
// system RAM (host-visible); subtracting its usage would hide real host memory from the guard, so nothing is subtracted.
int vk_guard_discount_heap(const VkPhysicalDeviceMemoryProperties& mp, VkPhysicalDeviceType type) {
    int best = -1;
    VkDeviceSize best_size = 0;
    for (uint32_t i = 0; i < mp.memoryHeapCount && i < VK_MAX_MEMORY_HEAPS; ++i) {
        if (!(mp.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT)) continue;
        bool host_visible = false;
        for (uint32_t t = 0; t < mp.memoryTypeCount; ++t)
            if (mp.memoryTypes[t].heapIndex == i && (mp.memoryTypes[t].propertyFlags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT)) host_visible = true;
        if (type != VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU && host_visible) continue;
        if (mp.memoryHeaps[i].size > best_size) {
            best = static_cast<int>(i);
            best_size = mp.memoryHeaps[i].size;
        }
    }
    return best;
}

uint64_t vk_guard_gpu_bytes() { return gpu_bytes_for_guard(); }

// ---- creation ---------------------------------------------------------------------------------------------------------
namespace {
// Overlays, recorders and frame rate tools put implicit layers into every Vulkan program, and a broken one makes vkCreateInstance or
// vkCreateDevice fail. The Vulkan loader leaves them out when this variable says so; it reads it at every vkCreateInstance (loader 1.3.234
// and newer, an older one ignores it). False: it cannot help here. Android's loader does not know it, and Streamline is started once per
// process, with the instance it saw.
bool leave_out_implicit_layers() {
#if defined(__ANDROID__)
    return false;
#else
    if (extras::temporal_dlss_started()) return false;
    constexpr const char* kName = "VK_LOADER_LAYERS_DISABLE";
    const char* set = std::getenv(kName);
    const std::string value = set && *set ? std::string(set) + ",~implicit~" : "~implicit~";
#ifdef _WIN32
    return SetEnvironmentVariableA(kName, value.c_str()) != 0;
#else
    return ::setenv(kName, value.c_str(), 1) == 0;
#endif
#endif
}
}  // namespace

std::unique_ptr<Device> Device::create(const DeviceDesc& desc, std::string* error) {
    std::string err, layers;
    for (bool again = false;; again = true) {
        std::unique_ptr<Device> d(new Device());
        d->impl_ = new Impl();
        if (d->init(desc, &err)) {
            if (again) NXLOG_W(kTag, "the device works without the other programs' Vulkan layers: one of them stopped it (%s)", layers.c_str());
            return d;
        }
        NXLOG_E(kTag, "device creation failed: %s", err.c_str());
        if (!again) layers = d->impl_->layers;
        const bool suspect = d->impl_->refused && !layers.empty();
        if (suspect && !again && leave_out_implicit_layers()) {
            NXLOG_W(kTag, "trying once more without the Vulkan layers of other programs (%s)", layers.c_str());
            continue;
        }
        if (suspect) err += ". Other programs add themselves to the graphics driver here (" + layers + "): close overlays and recorders, update the graphics driver, and try again";
        if (error) *error = err;
        return nullptr;
    }
}

bool Device::init(const DeviceDesc& desc, std::string* error) {
    auto fail = [&](const std::string& m) {
        *error = m;
        return false;
    };
#ifdef NDEBUG
    constexpr bool kDebugBuild = false;
#else
    constexpr bool kDebugBuild = true;
#endif
    const bool want_validation = desc.validation >= 0 ? desc.validation != 0 : config_get_bool("gfx", "validation", kDebugBuild);
    const bool headless = desc.headless >= 0 ? desc.headless != 0 : config_get_bool("gfx", "headless", false);
    std::string gpu_want = !desc.gpu.empty() ? desc.gpu : config_get_str("gfx", "gpu", "");

    // DLSS / DLAA: Streamline must see the instance, device and swapchain calls, so the loader functions come from sl.interposer.dll
    if (PFN_vkGetInstanceProcAddr sl_gipa = extras::streamline_preinit()) {
        volkInitializeCustom(sl_gipa);
    } else {
#if defined(__APPLE__)
        // volk's Apple path dlopens a bare "libvulkan.1.dylib", which dyld resolves against the working directory and the
        // fallback paths, not the executable. The runtime ships MoltenVK next to the executable (cmake/gfx.cmake), so
        // open it by that path first; the bare names stay as the fallback for a system-wide SDK.
        void* loader = ::dlopen("@executable_path/libvulkan.1.dylib", RTLD_NOW | RTLD_LOCAL);
        if (!loader) loader = ::dlopen("libvulkan.1.dylib", RTLD_NOW | RTLD_LOCAL);
        if (loader) {
            auto gipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(::dlsym(loader, "vkGetInstanceProcAddr"));
            if (!gipa) return fail("the Vulkan loader next to the executable offers no vkGetInstanceProcAddr");
            volkInitializeCustom(gipa);
        } else if (volkInitialize() != VK_SUCCESS) {
            return fail("no Vulkan loader found: libvulkan.1.dylib is not next to the executable (install the LunarG Vulkan SDK for macOS, or copy MoltenVK there)");
        }
#elif defined(__ANDROID__)
        // [gfx] vulkan_driver_dir: a driver the player installed, behind a private copy of the system loader
        // (src/os/os_android_vkdriver.cpp). Empty (the default) or not loadable: the system loader, as before.
        if (void* custom = os::custom_vulkan_gipa()) {
            volkInitializeCustom(reinterpret_cast<PFN_vkGetInstanceProcAddr>(custom));
        } else if (volkInitialize() != VK_SUCCESS) {
            return fail("no Vulkan loader found (libvulkan.so)");
        }
#else
        if (volkInitialize() != VK_SUCCESS) return fail("no Vulkan loader found (vulkan-1.dll)");
#endif
    }
    uint32_t inst_version = 0;
    vkEnumerateInstanceVersion(&inst_version);
    if (inst_version < VK_API_VERSION_1_3) return fail("Vulkan 1.3 is required; the loader offers less");

    if (!headless && !platform::has_window()) return fail("no platform window: create one (platform::create_window) or run headless");

    // layers and extensions
    uint32_t n = 0;
    vkEnumerateInstanceLayerProperties(&n, nullptr);
    std::vector<VkLayerProperties> layers(n);
    vkEnumerateInstanceLayerProperties(&n, layers.data());
    for (const VkLayerProperties& l : layers)
        if (std::strcmp(l.layerName, kValidationLayer)) impl_->layers += (impl_->layers.empty() ? "" : ", ") + std::string(l.layerName);
    if (!impl_->layers.empty()) NXLOG_I(kTag, "Vulkan layers on this system: %s", impl_->layers.c_str());
    auto has_layer = [&](const char* name) {
        for (auto& l : layers) if (!std::strcmp(l.layerName, name)) return true;
        return false;
    };
    vkEnumerateInstanceExtensionProperties(nullptr, &n, nullptr);
    std::vector<VkExtensionProperties> iexts(n);
    vkEnumerateInstanceExtensionProperties(nullptr, &n, iexts.data());
    auto has_iext = [&](const char* name) {
        for (auto& e : iexts) if (!std::strcmp(e.extensionName, name)) return true;
        return false;
    };

    std::vector<const char*> inst_layers, inst_exts;
    if (want_validation) {
        if (has_layer(kValidationLayer)) {
            inst_layers.push_back(kValidationLayer);
            validation_ = true;
        } else {
            NXLOG_W(kTag, "validation requested but %s is not installed (Vulkan SDK): continuing without", kValidationLayer);
        }
    }
    if (!headless) {
        uint32_t cnt = 0;
        const char* const* pe = platform::vulkan_instance_extensions(&cnt);
        for (uint32_t i = 0; pe && i < cnt; ++i) inst_exts.push_back(pe[i]);
    }
    // macOS: MoltenVK is a portability (non-conformant) driver. A portability implementation lists no device unless the instance asks
    // for portability devices, and it keeps VK_KHR_portability_subset off the device until this is set. KosmicKrisp is conformant and
    // is listed either way; without the flag a Vulkan Loader (the LunarG SDK, the loader bundled in the app) hides MoltenVK entirely.
    const bool x_portability = has_iext(VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME);
    if (x_portability) inst_exts.push_back(VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME);
    const bool x_colorspace = !headless && has_iext(VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME);   // HDR10 / scRGB entries in the surface format list
    if (x_colorspace) inst_exts.push_back(VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME);
    // VK_KHR_present_wait2 builds on it: the surface says there whether it can wait
    const bool x_caps2 = !headless && has_iext(VK_KHR_GET_SURFACE_CAPABILITIES_2_EXTENSION_NAME);
    if (x_caps2) inst_exts.push_back(VK_KHR_GET_SURFACE_CAPABILITIES_2_EXTENSION_NAME);
    if (has_iext(VK_EXT_DEBUG_UTILS_EXTENSION_NAME)) {
        // the extension is on whenever it is there (command buffer labels for the game's debug groups, RenderDoc); the messenger only with validation
        inst_exts.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
        debug_utils_ = validation_;
        features_.debug_labels = true;
    }
    VkValidationFeatureEnableEXT enables[] = {VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT};
    VkValidationFeaturesEXT vfeat = {VK_STRUCTURE_TYPE_VALIDATION_FEATURES_EXT};
    vfeat.enabledValidationFeatureCount = 1;
    vfeat.pEnabledValidationFeatures = enables;
    const bool vfeat_ok = validation_ && has_iext(VK_EXT_VALIDATION_FEATURES_EXTENSION_NAME);
    if (vfeat_ok) inst_exts.push_back(VK_EXT_VALIDATION_FEATURES_EXTENSION_NAME);

    VkDebugUtilsMessengerCreateInfoEXT dbg = {VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT};
    dbg.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT |
                          VK_DEBUG_UTILS_MESSAGE_SEVERITY_INFO_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_VERBOSE_BIT_EXT;
    dbg.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT |
                      VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
    dbg.pfnUserCallback = debug_callback;
    dbg.pUserData = impl_;
    if (vfeat_ok) vfeat.pNext = &dbg;   // messages from instance creation and destruction too

    VkApplicationInfo app = {VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.pApplicationName = desc.app_name.c_str();
    app.applicationVersion = 1;
    app.pEngineName = "nxrt";
    app.engineVersion = 1;
    app.apiVersion = VK_API_VERSION_1_3;
    VkInstanceCreateInfo ici = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    ici.pApplicationInfo = &app;
    ici.enabledLayerCount = static_cast<uint32_t>(inst_layers.size());
    ici.ppEnabledLayerNames = inst_layers.data();
    ici.enabledExtensionCount = static_cast<uint32_t>(inst_exts.size());
    ici.ppEnabledExtensionNames = inst_exts.data();
    if (x_portability) ici.flags |= VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR;
    ici.pNext = vfeat_ok ? static_cast<void*>(&vfeat) : (debug_utils_ ? static_cast<void*>(&dbg) : nullptr);
    VkResult r = vkCreateInstance(&ici, nullptr, &instance_);
    impl_->refused = r != VK_SUCCESS;
    if (impl_->refused) return fail("vkCreateInstance failed (" + std::to_string(r) + ")");
    volkLoadInstance(instance_);
    features_.swapchain_colorspace = x_colorspace;
    if (debug_utils_) vkCreateDebugUtilsMessengerEXT(instance_, &dbg, nullptr, &messenger_);

    if (!headless) {
        uint64_t s = 0;
        if (!create_window_surface(instance_, &s)) return fail("could not create the Vulkan surface for the window");
        surface_ = reinterpret_cast<VkSurfaceKHR>(s);
        owns_platform_surface_ = true;
    }

    // physical devices
    uint32_t ndev = 0;
    vkEnumeratePhysicalDevices(instance_, &ndev, nullptr);
    if (!ndev) return fail("no Vulkan physical device");
    std::vector<VkPhysicalDevice> devs(ndev);
    vkEnumeratePhysicalDevices(instance_, &ndev, devs.data());

    // luid/uuid: the adapter's identity, used to find one GPU listed twice by two installed drivers (below).
    struct Cand {
        VkPhysicalDevice pd; uint32_t qfam; bool eligible; std::string why;
        bool luid_valid = false; uint8_t luid[VK_LUID_SIZE] = {}; uint8_t uuid[VK_UUID_SIZE] = {};
    };
    std::vector<Cand> cands;
    for (uint32_t i = 0; i < ndev; ++i) {
        VkPhysicalDeviceIDProperties idp = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES};
        VkPhysicalDeviceProperties2 p2 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &idp};
        vkGetPhysicalDeviceProperties2(devs[i], &p2);
        const VkPhysicalDeviceProperties& p = p2.properties;
        GpuInfo gi;
        gi.index = i;
        gi.name = p.deviceName;
        gi.vendor_id = p.vendorID;
        gi.device_id = p.deviceID;
        gi.type = static_cast<int>(p.deviceType);
        gi.api_version = p.apiVersion;
        gi.driver_version = p.driverVersion;
        VkPhysicalDeviceMemoryProperties mp;
        vkGetPhysicalDeviceMemoryProperties(devs[i], &mp);
        for (uint32_t h = 0; h < mp.memoryHeapCount; ++h)
            if (mp.memoryHeaps[h].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) gi.vram_bytes = std::max<uint64_t>(gi.vram_bytes, mp.memoryHeaps[h].size);

        Cand c{devs[i], UINT32_MAX, true, ""};
        c.luid_valid = idp.deviceLUIDValid == VK_TRUE;
        std::memcpy(c.luid, idp.deviceLUID, VK_LUID_SIZE);
        std::memcpy(c.uuid, idp.deviceUUID, VK_UUID_SIZE);
        if (p.apiVersion < VK_API_VERSION_1_3) { c.eligible = false; c.why = "Vulkan 1.3 not supported"; }
        if (c.eligible) {
            VkPhysicalDeviceVulkan13Features f13 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
            VkPhysicalDeviceFeatures2 f2 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &f13};
            vkGetPhysicalDeviceFeatures2(devs[i], &f2);
            if (!f13.dynamicRendering || !f13.synchronization2) { c.eligible = false; c.why = "dynamic rendering / synchronization2 missing"; }
        }
        if (c.eligible && !headless) {
            uint32_t ne = 0;
            vkEnumerateDeviceExtensionProperties(devs[i], nullptr, &ne, nullptr);
            std::vector<VkExtensionProperties> ex(ne);
            vkEnumerateDeviceExtensionProperties(devs[i], nullptr, &ne, ex.data());
            bool sw = false;
            for (auto& e : ex) if (!std::strcmp(e.extensionName, VK_KHR_SWAPCHAIN_EXTENSION_NAME)) sw = true;
            if (!sw) { c.eligible = false; c.why = "no VK_KHR_swapchain"; }
        }
        uint32_t nq = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(devs[i], &nq, nullptr);
        std::vector<VkQueueFamilyProperties> qf(nq);
        vkGetPhysicalDeviceQueueFamilyProperties(devs[i], &nq, qf.data());
        for (uint32_t q = 0; q < nq && c.eligible && c.qfam == UINT32_MAX; ++q) {
            if (!(qf[q].queueFlags & VK_QUEUE_GRAPHICS_BIT) || !(qf[q].queueFlags & VK_QUEUE_COMPUTE_BIT)) continue;
            if (!headless) {
                VkBool32 present = VK_FALSE;
                vkGetPhysicalDeviceSurfaceSupportKHR(devs[i], q, surface_, &present);
                if (!present) continue;
            }
            c.qfam = q;
        }
        if (c.eligible && c.qfam == UINT32_MAX) { c.eligible = false; c.why = headless ? "no graphics+compute queue" : "no queue family that draws and presents"; }
        gi.can_present = c.eligible;
        gpus_.push_back(gi);
        cands.push_back(c);
        NXLOG_I(kTag, "GPU %u: %s (%s, Vulkan %u.%u.%u, driver 0x%08x, %.1f GiB)%s%s", i, p.deviceName, type_name(gi.type),
                VK_API_VERSION_MAJOR(p.apiVersion), VK_API_VERSION_MINOR(p.apiVersion), VK_API_VERSION_PATCH(p.apiVersion),
                p.driverVersion, static_cast<double>(gi.vram_bytes) / (1024.0 * 1024.0 * 1024.0),
                c.eligible ? "" : " NOT USABLE: ", c.eligible ? "" : c.why.c_str());
    }

    // One GPU, two drivers: a leftover driver package (often an APU's older Radeon driver, whose Vulkan driver also lists
    // the discrete card) shows the same adapter a second time. The old user-mode driver against the new kernel driver
    // crashes inside the driver on the first frames, and the default rule cannot tell the two apart (same type, same
    // memory), so the copy with the older Vulkan / driver version is dropped before the rule runs.
    auto same_adapter = [](const Cand& a, const Cand& b) {
        if (a.luid_valid && b.luid_valid) return std::memcmp(a.luid, b.luid, VK_LUID_SIZE) == 0;
        static const uint8_t zero[VK_UUID_SIZE] = {};
        return std::memcmp(a.uuid, zero, VK_UUID_SIZE) != 0 && std::memcmp(a.uuid, b.uuid, VK_UUID_SIZE) == 0;
    };
    for (size_t i = 0; i < cands.size(); ++i) {
        for (size_t j = 0; j < cands.size() && cands[i].eligible; ++j) {
            if (i == j || !cands[j].eligible || !same_adapter(cands[i], cands[j])) continue;
            const auto vi = std::make_tuple(gpus_[i].api_version, gpus_[i].driver_version, i < j);
            const auto vj = std::make_tuple(gpus_[j].api_version, gpus_[j].driver_version, j < i);
            if (vi > vj) continue;   // i is the newer copy (equal versions: the first one listed stays)
            cands[i].eligible = false;
            cands[i].why = "older driver for the same GPU as GPU " + std::to_string(j);
            gpus_[i].can_present = false;
            NXLOG_W(kTag, "GPU %zu NOT USABLE: %s (two graphics drivers are installed for this GPU; reinstalling the "
                    "graphics driver removes the old one)", i, cands[i].why.c_str());
        }
    }

    // The rule runs over the usable devices only; a numeric override is an index into the list logged above.
    std::vector<GpuCandidate> usable;
    std::vector<size_t> usable_to_all;
    for (size_t i = 0; i < gpus_.size(); ++i) {
        if (!cands[i].eligible) continue;
        usable.push_back({gpus_[i].name, gpus_[i].type, gpus_[i].vram_bytes});
        usable_to_all.push_back(i);
    }
    if (usable.empty()) return fail("no usable Vulkan 1.3 GPU");
    std::string want = lower(gpu_want);
    bool numeric = !want.empty() && want.size() <= 2 && std::isdigit(static_cast<unsigned char>(want[0]));
    if (numeric) {
        const size_t idx = static_cast<size_t>(std::strtoul(want.c_str(), nullptr, 10));
        auto it = std::find(usable_to_all.begin(), usable_to_all.end(), idx);
        want = it != usable_to_all.end() ? std::to_string(it - usable_to_all.begin()) : std::string("\x01no-such-gpu");
    }
    bool matched = true;
    const size_t pick = usable_to_all[pick_gpu(usable, want.c_str(), &matched)];
    gpu_override_matched_ = matched;
    if (!matched) NXLOG_W(kTag, "gpu override '%s' matches no usable GPU: using the default", gpu_want.c_str());
    gpu_index_ = pick;
    physical_ = cands[pick].pd;
    queue_family_ = cands[pick].qfam;
    NXLOG_I(kTag, "using GPU %zu: %s%s", pick, gpus_[pick].name.c_str(), gpu_want.empty() ? " (default rule)" : " (override)");
    vkGetPhysicalDeviceProperties(physical_, &props_);

    // features: the NVN back end wants everything the GPU offers (translated Maxwell shaders use Float64, subgroup operations,
    // DrawParameters, image gather, non-uniform indexing, geometry stages ...), so the device is created with every core 1.0
    // to 1.3 feature that is available (except robustBufferAccess) plus the extension features below.
    uint32_t next = 0;
    vkEnumerateDeviceExtensionProperties(physical_, nullptr, &next, nullptr);
    std::vector<VkExtensionProperties> dexts(next);
    vkEnumerateDeviceExtensionProperties(physical_, nullptr, &next, dexts.data());
    auto has_dext = [&](const char* name) {
        for (auto& e : dexts) if (!std::strcmp(e.extensionName, name)) return true;
        return false;
    };
    VkPhysicalDeviceVulkan11Features a11 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES};
    VkPhysicalDeviceVulkan12Features a12 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
    VkPhysicalDeviceVulkan13Features a13 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
    VkPhysicalDeviceFragmentShaderInterlockFeaturesEXT afsi = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FRAGMENT_SHADER_INTERLOCK_FEATURES_EXT};
    VkPhysicalDeviceDepthClipControlFeaturesEXT adcc = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DEPTH_CLIP_CONTROL_FEATURES_EXT};
    VkPhysicalDeviceDepthClipEnableFeaturesEXT adce = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DEPTH_CLIP_ENABLE_FEATURES_EXT};
    VkPhysicalDeviceCustomBorderColorFeaturesEXT acbc = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_CUSTOM_BORDER_COLOR_FEATURES_EXT};
    VkPhysicalDeviceExtendedDynamicState3FeaturesEXT aeds3 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_3_FEATURES_EXT};
    VkPhysicalDeviceVertexInputDynamicStateFeaturesEXT avids = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VERTEX_INPUT_DYNAMIC_STATE_FEATURES_EXT};
    VkPhysicalDeviceDynamicRenderingUnusedAttachmentsFeaturesEXT adrua = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_UNUSED_ATTACHMENTS_FEATURES_EXT};
    VkPhysicalDeviceGraphicsPipelineLibraryFeaturesEXT agpl = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_GRAPHICS_PIPELINE_LIBRARY_FEATURES_EXT};
    VkPhysicalDeviceTransformFeedbackFeaturesEXT atfb = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TRANSFORM_FEEDBACK_FEATURES_EXT};
    VkPhysicalDeviceIndexTypeUint8FeaturesEXT au8 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_INDEX_TYPE_UINT8_FEATURES_EXT};
    VkPhysicalDeviceAttachmentFeedbackLoopLayoutFeaturesEXT afbl = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ATTACHMENT_FEEDBACK_LOOP_LAYOUT_FEATURES_EXT};
    VkPhysicalDevicePresentIdFeaturesKHR apid = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_ID_FEATURES_KHR};
    VkPhysicalDeviceAntiLagFeaturesAMD aal = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ANTI_LAG_FEATURES_AMD};
    VkPhysicalDeviceFaultFeaturesEXT afault = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FAULT_FEATURES_EXT};
    VkPhysicalDeviceImageCompressionControlFeaturesEXT aicc = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_COMPRESSION_CONTROL_FEATURES_EXT};
    VkPhysicalDeviceFragmentShadingRateFeaturesKHR afsr = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FRAGMENT_SHADING_RATE_FEATURES_KHR};
    std::vector<const char*> dev_exts;
    void* chain = nullptr;
    auto add_ext = [&](const char* name, void* feat_struct) {
        if (!has_dext(name)) return false;
        dev_exts.push_back(name);
        // every extension feature struct is { sType, pNext, ... }: link it into the chain
        struct Base { VkStructureType s; void* n; };
        static_cast<Base*>(feat_struct)->n = chain;
        chain = feat_struct;
        return true;
    };
    const bool x_fsi = add_ext(VK_EXT_FRAGMENT_SHADER_INTERLOCK_EXTENSION_NAME, &afsi);
    const bool x_dcc = add_ext(VK_EXT_DEPTH_CLIP_CONTROL_EXTENSION_NAME, &adcc);
    const bool x_dce = add_ext(VK_EXT_DEPTH_CLIP_ENABLE_EXTENSION_NAME, &adce);
    const bool x_cbc = add_ext(VK_EXT_CUSTOM_BORDER_COLOR_EXTENSION_NAME, &acbc);
    const bool x_eds3 = add_ext(VK_EXT_EXTENDED_DYNAMIC_STATE_3_EXTENSION_NAME, &aeds3);
    const bool x_vids = add_ext(VK_EXT_VERTEX_INPUT_DYNAMIC_STATE_EXTENSION_NAME, &avids);
    const bool x_drua = add_ext(VK_EXT_DYNAMIC_RENDERING_UNUSED_ATTACHMENTS_EXTENSION_NAME, &adrua);
    const bool x_tfb = add_ext(VK_EXT_TRANSFORM_FEEDBACK_EXTENSION_NAME, &atfb);
    // 8-bit index buffers (the EXT and the KHR extension share the feature struct)
    const bool x_u8 = add_ext(VK_EXT_INDEX_TYPE_UINT8_EXTENSION_NAME, &au8) || add_ext("VK_KHR_index_type_uint8", &au8);
    // draws that sample their own colour attachment (the NVN replay's feedback draws) without a copy of it
    const bool x_fbl = add_ext(VK_EXT_ATTACHMENT_FEEDBACK_LOOP_LAYOUT_EXTENSION_NAME, &afbl);
    // pipelines linked from separately compiled shader parts (nvn_gpl.cpp): needs VK_KHR_pipeline_library next to the extension itself
    const bool x_gpl = has_dext(VK_KHR_PIPELINE_LIBRARY_EXTENSION_NAME) && has_dext(VK_EXT_GRAPHICS_PIPELINE_LIBRARY_EXTENSION_NAME) &&
                       add_ext(VK_EXT_GRAPHICS_PIPELINE_LIBRARY_EXTENSION_NAME, &agpl);
    if (x_gpl) dev_exts.push_back(VK_KHR_PIPELINE_LIBRARY_EXTENSION_NAME);
    // one colour calculation for 2x2 pixels in chosen passes: the extension changes every pipeline's dynamic state, so only when the setting asks
    const bool fsr_wanted = config_get_bool("gfx", "coarse_shading", false);
    const bool x_fsr = fsr_wanted && add_ext(VK_KHR_FRAGMENT_SHADING_RATE_EXTENSION_NAME, &afsr);
    // display extras: HDR metadata and the latency extensions (low_latency2 needs present_id; neither is used unless the settings ask)
    const bool x_hdrmd = !headless && has_dext(VK_EXT_HDR_METADATA_EXTENSION_NAME);
    if (x_hdrmd) dev_exts.push_back(VK_EXT_HDR_METADATA_EXTENSION_NAME);
    const bool x_pid = !headless && add_ext(VK_KHR_PRESENT_ID_EXTENSION_NAME, &apid);
    const bool x_ll2 = x_pid && has_dext(VK_NV_LOW_LATENCY_2_EXTENSION_NAME);
    if (x_ll2) dev_exts.push_back(VK_NV_LOW_LATENCY_2_EXTENSION_NAME);
    const bool x_aal = !headless && add_ext(VK_AMD_ANTI_LAG_EXTENSION_NAME, &aal);
    // present_timing.h: when a frame reaches the screen. Nothing waits on it until [latency] present_stats, vblank_lock or the frame rate
    // counter's input lag asks, and the counter can ask at any time, so it is enabled whenever offered.
    VkPhysicalDevicePresentWaitFeaturesKHR apw = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_WAIT_FEATURES_KHR};
    const bool x_pw = x_pid && add_ext(VK_KHR_PRESENT_WAIT_EXTENSION_NAME, &apw);
    // the newer pair of extensions, on devices without the older one (phones)
    VkPhysicalDevicePresentId2FeaturesKHR apid2 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_ID_2_FEATURES_KHR};
    VkPhysicalDevicePresentWait2FeaturesKHR apw2 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_WAIT_2_FEATURES_KHR};
    const bool x_pw2 = !x_pw && x_caps2 && has_dext(VK_KHR_PRESENT_WAIT_2_EXTENSION_NAME) && add_ext(VK_KHR_PRESENT_ID_2_EXTENSION_NAME, &apid2) &&
                       add_ext(VK_KHR_PRESENT_WAIT_2_EXTENSION_NAME, &apw2);
    const bool pw_exposed = has_dext(VK_KHR_PRESENT_WAIT_EXTENSION_NAME), pid_exposed = has_dext(VK_KHR_PRESENT_ID_EXTENSION_NAME);   // offered by the device (log line only)
    // the other presentation-timing extensions, for the log line: which of them this driver stack offers
    const bool pw2_exposed = has_dext(VK_KHR_PRESENT_WAIT_2_EXTENSION_NAME), ptim_exposed = has_dext("VK_EXT_present_timing"), gdt_exposed = has_dext("VK_GOOGLE_display_timing");
    // A portability driver (MoltenVK) must have VK_KHR_portability_subset enabled when it offers it: the spec requires it, and
    // MoltenVK refuses vkCreateDevice (VK_ERROR_EXTENSION_NOT_PRESENT) otherwise. The name is spelled out: its macros live in
    // vulkan_beta.h, behind VK_ENABLE_BETA_EXTENSIONS, and enabling the extension needs none of its structs.
    static constexpr const char* kPortabilitySubset = "VK_KHR_portability_subset";
    const bool x_portability_subset = has_dext(kPortabilitySubset);
    if (x_portability_subset) {
        dev_exts.push_back(kPortabilitySubset);
        log_portability_subset(physical_);
    }
    features_.external_memory_host = has_dext(VK_EXT_EXTERNAL_MEMORY_HOST_EXTENSION_NAME);
    if (features_.external_memory_host) dev_exts.push_back(VK_EXT_EXTERNAL_MEMORY_HOST_EXTENSION_NAME);
    // Android drivers: guest memory backed by AHardwareBuffers can be imported ([nvn] pool_ahb). Also where the driver offers host-memory
    // import (Mali): on a Linux kernel the pools take the copy path anyway (nvn_pool_copy.cpp auto_copy), so AHB cells replace shadows there
    // too. The names are spelled out: their macros live in vulkan_android.h. Desktop drivers offer neither.
    static constexpr const char* kAhbExt = "VK_ANDROID_external_memory_android_hardware_buffer";
    static constexpr const char* kForeignExt = "VK_EXT_queue_family_foreign";
    features_.ahb_import = has_dext(kAhbExt) && has_dext(kForeignExt);
    if (features_.ahb_import) { dev_exts.push_back(kAhbExt); dev_exts.push_back(kForeignExt); }
    if (!headless && extras::framegen::wanted()) {   // frame generation: sync files with the library's device, and the time each frame is shown at
        features_.semaphore_fd = has_dext(VK_KHR_EXTERNAL_SEMAPHORE_FD_EXTENSION_NAME);
        if (features_.semaphore_fd) dev_exts.push_back(VK_KHR_EXTERNAL_SEMAPHORE_FD_EXTENSION_NAME);
        features_.display_timing = has_dext(VK_GOOGLE_DISPLAY_TIMING_EXTENSION_NAME);
        if (features_.display_timing) dev_exts.push_back(VK_GOOGLE_DISPLAY_TIMING_EXTENSION_NAME);
    }
    if (has_dext(VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME)) { dev_exts.push_back(VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME); features_.push_descriptor = true; }
    // device-lost diagnostics (report_lost): checkpoints before each dispatch (`dispatch`, the default) or each dispatch and draw (`all`);
    // `off` leaves the extension off (NVIDIA's driver may track checkpoints once it is enabled). The fault report is on whenever offered.
    const std::string ck_mode = lower(config_get_str("gfx", "gpu_checkpoints", "dispatch"));
    const int ck_level = ck_mode == "off" ? 0 : ck_mode == "all" ? 2 : 1;
    if (ck_mode != "off" && ck_mode != "all" && ck_mode != "dispatch")
        NXLOG_W(kTag, "[gfx] gpu_checkpoints = '%s' is not dispatch, all or off: using dispatch", ck_mode.c_str());
    const bool x_ck = ck_level > 0 && has_dext(VK_NV_DEVICE_DIAGNOSTIC_CHECKPOINTS_EXTENSION_NAME);
    if (x_ck) dev_exts.push_back(VK_NV_DEVICE_DIAGNOSTIC_CHECKPOINTS_EXTENSION_NAME);
    const bool x_fault = add_ext(VK_EXT_DEVICE_FAULT_EXTENSION_NAME, &afault);
    compression_query_ = config_get_bool("prof", "image_compression", false) && add_ext(VK_EXT_IMAGE_COMPRESSION_CONTROL_EXTENSION_NAME, &aicc);
    // availability query: one chain holding all the structs
    a11.pNext = &a12; a12.pNext = &a13; a13.pNext = chain;
    VkPhysicalDeviceFeatures2 avail = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &a11};
    vkGetPhysicalDeviceFeatures2(physical_, &avail);
    // the same chain, as it was filled in, enables everything that is available (minus robustness, which costs speed)
    a13.dynamicRendering = VK_TRUE;
    a13.synchronization2 = VK_TRUE;
    a13.robustImageAccess = VK_FALSE;
    avail.features.robustBufferAccess = VK_FALSE;
    VkPhysicalDeviceFeatures2& en = avail;
    const VkPhysicalDeviceFeatures& af = avail.features;
    features_.bc = af.textureCompressionBC;
    features_.astc_ldr = af.textureCompressionASTC_LDR;
    features_.etc2 = af.textureCompressionETC2;
    features_.sampler_anisotropy = af.samplerAnisotropy;
    features_.independent_blend = af.independentBlend;
    features_.depth_clamp = af.depthClamp;
    features_.fill_mode_non_solid = af.fillModeNonSolid;
    features_.timeline_semaphore = a12.timelineSemaphore;
    features_.dynamic_rendering = true;
    features_.synchronization2 = true;
    features_.geometry_shader = af.geometryShader;
    features_.shader_float64 = af.shaderFloat64;
    features_.shader_int64 = af.shaderInt64;
    features_.dual_src_blend = af.dualSrcBlend;
    features_.logic_op = af.logicOp;
    features_.multi_viewport = af.multiViewport;
    features_.shader_clip_distance = af.shaderClipDistance;
    features_.shader_cull_distance = af.shaderCullDistance;
    features_.vertex_pipeline_stores = af.vertexPipelineStoresAndAtomics;
    features_.depth_bounds = af.depthBounds;
    features_.depth_bias_clamp = af.depthBiasClamp;
    features_.wide_lines = af.wideLines;
    features_.large_points = af.largePoints;
    features_.image_cube_array = af.imageCubeArray;
    features_.occlusion_query = true;   // occlusion queries are core
    features_.occlusion_query_precise = af.occlusionQueryPrecise;
    features_.pipeline_statistics_query = af.pipelineStatisticsQuery;
    features_.sparse_binding = af.sparseBinding;
    features_.sparse_residency_image2d = af.sparseResidencyImage2D;
    features_.sparse_residency_image3d = af.sparseResidencyImage3D;
    features_.sparse_residency_aliased = af.sparseResidencyAliased;
    features_.sparse_residency_buffer = af.sparseResidencyBuffer;
    {
        uint32_t nq = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(physical_, &nq, nullptr);
        std::vector<VkQueueFamilyProperties> qf(nq);
        vkGetPhysicalDeviceQueueFamilyProperties(physical_, &nq, qf.data());
        features_.sparse_queue = queue_family_ < nq && (qf[queue_family_].queueFlags & VK_QUEUE_SPARSE_BINDING_BIT) != 0;
    }
    features_.shader_draw_parameters = a11.shaderDrawParameters;
    features_.sampler_mirror_clamp_to_edge = a12.samplerMirrorClampToEdge;
    features_.descriptor_indexing = a12.descriptorIndexing && a12.shaderSampledImageArrayNonUniformIndexing;
    features_.host_query_reset = a12.hostQueryReset;
    features_.fragment_shader_interlock = x_fsi && afsi.fragmentShaderPixelInterlock;
    features_.depth_clip_control = x_dcc && adcc.depthClipControl;
    features_.depth_clip_enable = x_dce && adce.depthClipEnable;
    features_.custom_border_color = x_cbc && acbc.customBorderColors && acbc.customBorderColorWithoutFormat;
    features_.extended_dynamic_state3 = x_eds3;
    features_.vertex_input_dynamic_state = x_vids && avids.vertexInputDynamicState;
    features_.dynamic_rendering_unused_attachments = x_drua && adrua.dynamicRenderingUnusedAttachments;
    features_.transform_feedback = x_tfb && atfb.transformFeedback;
    features_.fragment_shading_rate = x_fsr && afsr.pipelineFragmentShadingRate;
    if (fsr_wanted) NXLOG_I(kTag, "[gfx] coarse_shading: %s", features_.fragment_shading_rate ? "on (a rate per draw)" : "not offered by this GPU, off");
    features_.index_type_uint8 = x_u8 && au8.indexTypeUint8;
    features_.attachment_feedback_loop = x_fbl && afbl.attachmentFeedbackLoopLayout;
    if (features_.transform_feedback) {   // transformFeedbackQueries is a property: the primitive counters of indirect draws under feedback need it
        VkPhysicalDeviceTransformFeedbackPropertiesEXT tfp = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TRANSFORM_FEEDBACK_PROPERTIES_EXT};
        VkPhysicalDeviceProperties2 tfpp = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &tfp};
        vkGetPhysicalDeviceProperties2(physical_, &tfpp);
        features_.transform_feedback_queries = tfp.transformFeedbackQueries == VK_TRUE;
    }
    features_.graphics_pipeline_library = x_gpl && agpl.graphicsPipelineLibrary;
    if (features_.graphics_pipeline_library) {
        // the libraries are compiled apart from each other, so the vertex shader's outputs and the fragment shader's inputs must not need matching interpolation decorations
        VkPhysicalDeviceGraphicsPipelineLibraryPropertiesEXT gp = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_GRAPHICS_PIPELINE_LIBRARY_PROPERTIES_EXT};
        VkPhysicalDeviceProperties2 gpp = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &gp};
        vkGetPhysicalDeviceProperties2(physical_, &gpp);
        features_.graphics_pipeline_library = gp.graphicsPipelineLibraryIndependentInterpolationDecoration == VK_TRUE;
        NXLOG_I(kTag, "pipeline libraries: fast linking %d, independent interpolation decoration %d", gp.graphicsPipelineLibraryFastLinking, gp.graphicsPipelineLibraryIndependentInterpolationDecoration);
    }
    features_.hdr_metadata = x_hdrmd;
    features_.present_id = x_pid && apid.presentId;
    features_.present_wait = x_pw && apw.presentWait && features_.present_id;
    features_.present_wait2 = x_pw2 && apid2.presentId2 && apw2.presentWait2;
    features_.low_latency2 = x_ll2 && features_.present_id;
    features_.anti_lag = x_aal && aal.antiLag;
    afault.deviceFaultVendorBinary = VK_FALSE;   // the report reads the description, addresses and vendor codes, never the binary dump
    features_.device_fault = x_fault && afault.deviceFault;
    features_.checkpoints = x_ck;
    NXLOG_I(kTag, "texture compression on this GPU: BC %s, ASTC-LDR %s, ETC2 %s", features_.bc ? "yes" : "no",
            features_.astc_ldr ? "yes" : "no", features_.etc2 ? "yes" : "no");
    NXLOG_I(kTag, "features: geometry %d float64 %d int64 %d dualSrc %d logicOp %d multiViewport %d drawParams %d descIndexing %d interlock %d depthClipControl %d customBorder %d hostMemImport %d pushDesc %d feedbackLoop %d",
            features_.geometry_shader, features_.shader_float64, features_.shader_int64, features_.dual_src_blend, features_.logic_op,
            features_.multi_viewport, features_.shader_draw_parameters, features_.descriptor_indexing, features_.fragment_shader_interlock,
            features_.depth_clip_control, features_.custom_border_color, features_.external_memory_host, features_.push_descriptor,
            features_.attachment_feedback_loop);
    {
        VkPhysicalDeviceExternalMemoryHostPropertiesEXT xh = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_MEMORY_HOST_PROPERTIES_EXT};
        VkPhysicalDeviceVulkan11Properties p11 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_PROPERTIES, features_.external_memory_host ? &xh : nullptr};
        VkPhysicalDeviceVulkan13Properties p13 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_PROPERTIES};
        p13.pNext = &p11;
        VkPhysicalDeviceProperties2 pp = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &p13};
        vkGetPhysicalDeviceProperties2(physical_, &pp);
        limits_.min_imported_host_alignment = features_.external_memory_host ? xh.minImportedHostPointerAlignment : 0;
        limits_.max_buffer_size = p13.maxBufferSize;
        limits_.subgroup_size = p11.subgroupSize;
        limits_.subgroup_ops = p11.subgroupSupportedOperations;
        limits_.subgroup_stages = p11.subgroupSupportedStages;
        limits_.min_subgroup_size = p13.minSubgroupSize;
        limits_.max_subgroup_size = p13.maxSubgroupSize;
        limits_.required_subgroup_stages = p13.requiredSubgroupSizeStages;
        limits_.subgroup_size_control = a13.subgroupSizeControl == VK_TRUE;
        limits_.max_compute_workgroup_subgroups = p13.maxComputeWorkgroupSubgroups;
        NXLOG_I(kTag, "subgroups: %u wide (%u..%u), size control %d, a size can be required for stages 0x%x, at most %u per compute workgroup",
                p11.subgroupSize, p13.minSubgroupSize, p13.maxSubgroupSize, limits_.subgroup_size_control ? 1 : 0,
                static_cast<unsigned>(p13.requiredSubgroupSizeStages), p13.maxComputeWorkgroupSubgroups);
        NXLOG_I(kTag, "subgroup operations: 0x%x in stages 0x%x", static_cast<unsigned>(p11.subgroupSupportedOperations),
                static_cast<unsigned>(p11.subgroupSupportedStages));
        limits_.max_memory_allocation_count = props_.limits.maxMemoryAllocationCount;
    }
    if (!headless) dev_exts.push_back(VK_KHR_SWAPCHAIN_EXTENSION_NAME);
    float prio = 1.0f;
    VkDeviceQueueCreateInfo qci[2] = {{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO}, {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO}};
    qci[0].queueFamilyIndex = queue_family_;
    qci[0].queueCount = 1;
    qci[0].pQueuePriorities = &prio;
    // [gfx] gpu_keepalive (extras/gpu_keepalive.h): one more queue, on a compute-only family, so the keep-alive's work runs beside the
    // frame's instead of between its commands. Without the key the device is created exactly as before (one queue).
    uint32_t aux_family = UINT32_MAX;
    float aux_prio = 0.0f;
    if (config_get_bool("gfx", "gpu_keepalive", false)) {
        uint32_t nqf = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(physical_, &nqf, nullptr);
        std::vector<VkQueueFamilyProperties> qfp(nqf);
        vkGetPhysicalDeviceQueueFamilyProperties(physical_, &nqf, qfp.data());
        for (uint32_t k = 0; k < nqf && aux_family == UINT32_MAX; ++k)
            if (k != queue_family_ && qfp[k].queueCount && (qfp[k].queueFlags & VK_QUEUE_COMPUTE_BIT) && !(qfp[k].queueFlags & VK_QUEUE_GRAPHICS_BIT))
                aux_family = k;
        if (aux_family == UINT32_MAX) NXLOG_W(kTag, "[gfx] gpu_keepalive: this GPU has no compute-only queue family; the keep-alive stays off");
        qci[1].queueFamilyIndex = aux_family;
        qci[1].queueCount = 1;
        qci[1].pQueuePriorities = &aux_prio;
    }
    VkDeviceCreateInfo dci = {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &en};
    dci.queueCreateInfoCount = aux_family == UINT32_MAX ? 1 : 2;
    dci.pQueueCreateInfos = qci;
    dci.enabledExtensionCount = static_cast<uint32_t>(dev_exts.size());
    dci.ppEnabledExtensionNames = dev_exts.data();
    r = vkCreateDevice(physical_, &dci, nullptr, &device_);
    impl_->refused = r != VK_SUCCESS;
    if (impl_->refused) return fail("vkCreateDevice failed (" + std::to_string(r) + ")");
    volkLoadDevice(device_); install_work_track();   // vk_work_track.h
    vkGetDeviceQueue(device_, queue_family_, 0, &queue_);
    if (aux_family != UINT32_MAX) {
        vkGetDeviceQueue(device_, aux_family, 0, &aux_queue_);
        aux_family_ = aux_family;
    }

    uint32_t nq = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(physical_, &nq, nullptr);
    std::vector<VkQueueFamilyProperties> qf(nq);
    vkGetPhysicalDeviceQueueFamilyProperties(physical_, &nq, qf.data());
    timestamp_valid_bits_ = qf[queue_family_].timestampValidBits;
    VkPipelineStageFlags2 ck_stages = 0;
    if (x_ck) {
        VkQueueFamilyCheckpointProperties2NV cp = {VK_STRUCTURE_TYPE_QUEUE_FAMILY_CHECKPOINT_PROPERTIES_2_NV};
        std::vector<VkQueueFamilyProperties2> qf2(nq, VkQueueFamilyProperties2{VK_STRUCTURE_TYPE_QUEUE_FAMILY_PROPERTIES_2});
        qf2[queue_family_].pNext = &cp;
        vkGetPhysicalDeviceQueueFamilyProperties2(physical_, &nq, qf2.data());
        ck_stages = cp.checkpointExecutionStageMask;
        impl_->checkpoints = std::make_unique<Impl::CheckpointRing>();
        checkpoint_level_ = vkCmdSetCheckpointNV && vkGetQueueCheckpointData2NV ? ck_level : 0;
    }
    if (!ck_level) NXLOG_I(kTag, "device-lost diagnostics: GPU checkpoints off ([gfx] gpu_checkpoints), driver fault report %s",
                           features_.device_fault ? "on" : "not offered");
    else NXLOG_I(kTag, "device-lost diagnostics: GPU checkpoints %s (stages %#llx), driver fault report %s",
                 checkpoint_level_ == 2 ? "before every dispatch and draw" : checkpoint_level_ ? "before every dispatch" : "not offered (NVIDIA only)",
                 static_cast<unsigned long long>(ck_stages), features_.device_fault ? "on" : "not offered");

    VmaVulkanFunctions vf = {};
    vf.vkGetInstanceProcAddr = vkGetInstanceProcAddr;
    vf.vkGetDeviceProcAddr = vkGetDeviceProcAddr;
    VmaAllocatorCreateInfo aci = {};
    aci.physicalDevice = physical_;
    aci.device = device_;
    aci.instance = instance_;
    aci.vulkanApiVersion = VK_API_VERSION_1_3;
    aci.pVulkanFunctions = &vf;
    // [gfx] vma_block_mb (0 = VMA's default, 256 MiB blocks on a large heap): the size of VMA's shared blocks. On a phone (a device that
    // imports AHardwareBuffers, features_.ahb_import) the default is 64: freed images left ~300 MiB of empty space in 256 MiB blocks, and
    // that is RAM nothing else can use (measured on a phone: 1280 MiB of blocks for ~980 MiB of allocations).
    const int64_t vma_block_mb = std::clamp<int64_t>(config_get_int("gfx", "vma_block_mb", features_.ahb_import ? 64 : 0), 0, 1024);
    aci.preferredLargeHeapBlockSize = static_cast<VkDeviceSize>(vma_block_mb) << 20;
    r = vmaCreateAllocator(&aci, &vma_);
    if (r != VK_SUCCESS) return fail("vmaCreateAllocator failed (" + std::to_string(r) + ")");
    register_vma_gauges(vma_, props_.deviceType);
    {
        const VkPhysicalDeviceMemoryProperties* mp = nullptr;
        vmaGetMemoryProperties(vma_, &mp);
        ordinary_memory_types_ = 0;
        for (uint32_t i = 0; i < mp->memoryTypeCount; ++i)
            if (!(mp->memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_PROTECTED_BIT)) ordinary_memory_types_ |= 1u << i;
    }
    if (config_get_bool("diag", "stutter_logs", true)) {   // [diag] stutter_logs: what the driver offers for import sizing and present pacing
        const VkPhysicalDeviceMemoryProperties* mp = nullptr;
        vmaGetMemoryProperties(vma_, &mp);
        std::string heaps, types;
        char b[96];
        for (uint32_t i = 0; mp && i < mp->memoryHeapCount; ++i) {
            std::snprintf(b, sizeof b, "%s%u:%llu MiB/0x%x", i ? " " : "", i, static_cast<unsigned long long>(mp->memoryHeaps[i].size >> 20), static_cast<unsigned>(mp->memoryHeaps[i].flags));
            heaps += b;
        }
        for (uint32_t i = 0; mp && i < mp->memoryTypeCount; ++i) {
            std::snprintf(b, sizeof b, "%s%u:heap%u/0x%x", i ? " " : "", i, mp->memoryTypes[i].heapIndex, static_cast<unsigned>(mp->memoryTypes[i].propertyFlags));
            types += b;
        }
        NXLOG_I(kTag, "vk: memory heaps %s; types %s; maxBufferSize %llu; VK_KHR_present_wait %s%s; VK_KHR_present_id %s; VK_KHR_present_wait2 %s%s; VK_EXT_present_timing %s; VK_GOOGLE_display_timing %s",
                heaps.c_str(), types.c_str(), static_cast<unsigned long long>(limits_.max_buffer_size), pw_exposed ? "yes" : "no", features_.present_wait ? " (enabled)" : "",
                pid_exposed ? "yes" : "no", pw2_exposed ? "yes" : "no", features_.present_wait2 ? " (enabled)" : "", ptim_exposed ? "yes" : "no", gdt_exposed ? "yes" : "no");
    }

    VkCommandPoolCreateInfo cpi = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    cpi.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT | VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    cpi.queueFamilyIndex = queue_family_;
    if (vkCreateCommandPool(device_, &cpi, nullptr, &impl_->once_pool) == VK_SUCCESS) vk_gauge_command_pools().add(1);
    VkFenceCreateInfo fci = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    if (vkCreateFence(device_, &fci, nullptr, &impl_->once_fence) == VK_SUCCESS) vk_gauge_fences().add(1);

    NXLOG_I(kTag, "device ready: %s, queue family %u, validation %s, %s", props_.deviceName, queue_family_, validation_ ? "on" : "off",
            headless ? "headless" : "window surface");
    vk_publish_perf_facts(physical_);     // the performance report's system block (nxrt/perf_report.h)
    return true;
}

Device::~Device() {
    if (device_ && !device_lost()) vkDeviceWaitIdle(device_);
    if (impl_) {
        if (impl_->once_fence) { vkDestroyFence(device_, impl_->once_fence, nullptr); vk_gauge_fences().sub(1); }
        if (impl_->once_pool) { vkDestroyCommandPool(device_, impl_->once_pool, nullptr); vk_gauge_command_pools().sub(1); }
    }
    if (impl_ && impl_->shadow_pool) vmaDestroyPool(vma_, impl_->shadow_pool);   // its buffers went with the NVN back end's pools
    unregister_vma_gauges();   // before the allocator goes: the gauges read it (the registry lock makes this wait for a running read)
    if (vma_) vmaDestroyAllocator(vma_);
    if (device_) vkDestroyDevice(device_, nullptr);
    if (surface_ && owns_platform_surface_) destroy_window_surface(instance_, reinterpret_cast<uint64_t>(surface_));
    if (messenger_) vkDestroyDebugUtilsMessengerEXT(instance_, messenger_, nullptr);
    if (instance_) vkDestroyInstance(instance_, nullptr);
    delete impl_;
}

void Device::note_result(VkResult result, const char* operation) {
    if (result != VK_ERROR_DEVICE_LOST) return;
    bool expected = false;
    if (device_lost_.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) report_lost(operation);
}

// ---- device-lost diagnostics ------------------------------------------------------------------------------------------
namespace {
using CheckpointRing = Device::Impl::CheckpointRing;

std::string work_text(const CheckpointRing& ring, uint64_t n) {
    if (!n) return "none yet";
    char b[192];
    CheckpointRing::Work w;
    if (!ring.get(n, &w)) {
        std::snprintf(b, sizeof b, "#%llu (no longer kept)", static_cast<unsigned long long>(n));
        return b;
    }
    const auto name = [&](int i) { return w.shader[i][0] ? std::string(w.shader[i], strnlen(w.shader[i], sizeof w.shader[i])) : std::string("-"); };
    const bool draw = w.kind == Device::Checkpoint::Draw;
    int len = draw ? std::snprintf(b, sizeof b, "#%llu draw, vertex shader %s, fragment shader %s", static_cast<unsigned long long>(n), name(0).c_str(), name(1).c_str())
                   : std::snprintf(b, sizeof b, "#%llu dispatch, compute shader %s", static_cast<unsigned long long>(n), name(0).c_str());
    const auto add = [&](const char* fmt, auto... v) { std::snprintf(b + len, sizeof b - static_cast<size_t>(len), fmt, v...); };
    const unsigned long long args = static_cast<unsigned long long>(w.b) << 32 | w.a;
    if (w.indirect && draw) add(", indirect from 0x%llx, at most %u draws", args, w.c);
    else if (w.indirect) add(", indirect from 0x%llx", args);
    else if (draw) add(", %u vertices, %u instances", w.a, w.b);
    else add(", %u x %u x %u groups", w.a, w.b, w.c);
    return b;
}

std::string stage_text(VkPipelineStageFlags2 stage) {
    switch (stage) {
        case VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT: return "indirect arguments";
        case VK_PIPELINE_STAGE_2_VERTEX_INPUT_BIT: return "vertex input";
        case VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT: return "vertex shader";
        case VK_PIPELINE_STAGE_2_TESSELLATION_CONTROL_SHADER_BIT: return "tessellation control shader";
        case VK_PIPELINE_STAGE_2_TESSELLATION_EVALUATION_SHADER_BIT: return "tessellation evaluation shader";
        case VK_PIPELINE_STAGE_2_GEOMETRY_SHADER_BIT: return "geometry shader";
        case VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT: return "fragment shader";
        case VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT: return "early depth test";
        case VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT: return "late depth test";
        case VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT: return "colour output";
        case VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT: return "compute shader";
        case VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT: return "transfer";
        default: break;
    }
    char b[40];
    std::snprintf(b, sizeof b, "stage 0x%llx", static_cast<unsigned long long>(stage));
    return b;
}

void report_checkpoints(const CheckpointRing& ring, VkQueue queue) {
    constexpr uint64_t kMaxListed = 16;   // chosen, not measured: enough to see the pass it was in, still one screen of log
    uint32_t count = 0;
    vkGetQueueCheckpointData2NV(queue, &count, nullptr);
    std::vector<VkCheckpointData2NV> reached(count, VkCheckpointData2NV{VK_STRUCTURE_TYPE_CHECKPOINT_DATA_2_NV});
    if (count) vkGetQueueCheckpointData2NV(queue, &count, reached.data());
    reached.resize(std::min<size_t>(count, reached.size()));
    if (reached.empty()) {
        NXLOG_E(kTag, "GPU checkpoints: the GPU had reached none");
        return;
    }
    uint64_t finished = 0, highest = 0;
    for (const VkCheckpointData2NV& r : reached) {
        const uint64_t n = reinterpret_cast<uintptr_t>(r.pCheckpointMarker);
        const std::string work = work_text(ring, n);
        if (r.stage == VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT) {
            finished = std::max(finished, n);
            NXLOG_E(kTag, "GPU checkpoint, bottom of pipe: everything before this work was finished: %s", work.c_str());
            continue;
        }
        highest = std::max(highest, n);
        if (r.stage == VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT) NXLOG_E(kTag, "GPU checkpoint, top of pipe: the GPU had got to this work: %s", work.c_str());
        else NXLOG_E(kTag, "GPU checkpoint, %s: this stage had got to: %s", stage_text(r.stage).c_str(), work.c_str());
    }
    if (!finished) return;
    highest = std::max(highest, finished);
    NXLOG_E(kTag, "work that may have been running:");
    const uint64_t end = std::min(highest, finished + kMaxListed - 1);
    for (uint64_t n = finished; n <= end; ++n) NXLOG_E(kTag, "  %s", work_text(ring, n).c_str());
    if (end < highest) NXLOG_E(kTag, "  ... up to #%llu", static_cast<unsigned long long>(highest));
}

const char* fault_address_text(VkDeviceFaultAddressTypeEXT type) {
    switch (type) {
        case VK_DEVICE_FAULT_ADDRESS_TYPE_NONE_EXT: return "no address";
        case VK_DEVICE_FAULT_ADDRESS_TYPE_READ_INVALID_EXT: return "invalid read";
        case VK_DEVICE_FAULT_ADDRESS_TYPE_WRITE_INVALID_EXT: return "invalid write";
        case VK_DEVICE_FAULT_ADDRESS_TYPE_EXECUTE_INVALID_EXT: return "invalid execute";
        case VK_DEVICE_FAULT_ADDRESS_TYPE_INSTRUCTION_POINTER_UNKNOWN_EXT: return "instruction pointer (unknown fault)";
        case VK_DEVICE_FAULT_ADDRESS_TYPE_INSTRUCTION_POINTER_INVALID_EXT: return "instruction pointer (invalid)";
        case VK_DEVICE_FAULT_ADDRESS_TYPE_INSTRUCTION_POINTER_FAULT_EXT: return "instruction pointer (at the fault)";
        default: return "unknown kind";
    }
}

void report_fault(VkDevice device) {
    VkDeviceFaultCountsEXT counts = {VK_STRUCTURE_TYPE_DEVICE_FAULT_COUNTS_EXT};
    VkResult r = vkGetDeviceFaultInfoEXT(device, &counts, nullptr);
    std::vector<VkDeviceFaultAddressInfoEXT> addresses(counts.addressInfoCount);
    std::vector<VkDeviceFaultVendorInfoEXT> vendor(counts.vendorInfoCount);
    VkDeviceFaultInfoEXT info = {VK_STRUCTURE_TYPE_DEVICE_FAULT_INFO_EXT};
    if (r == VK_SUCCESS || r == VK_INCOMPLETE) {
        counts.vendorBinarySize = 0;
        info.pAddressInfos = addresses.data();
        info.pVendorInfos = vendor.data();
        r = vkGetDeviceFaultInfoEXT(device, &counts, &info);
    }
    if (r != VK_SUCCESS && r != VK_INCOMPLETE) {
        NXLOG_E(kTag, "driver fault report: the driver gave none (%d)", static_cast<int>(r));
        return;
    }
    NXLOG_E(kTag, "driver fault report: %s", info.description[0] ? info.description : "(no description)");
    addresses.resize(std::min<size_t>(counts.addressInfoCount, addresses.size()));
    vendor.resize(std::min<size_t>(counts.vendorInfoCount, vendor.size()));
    for (const VkDeviceFaultAddressInfoEXT& a : addresses)
        NXLOG_E(kTag, "  %s at 0x%llx, precision 0x%llx", fault_address_text(a.addressType), static_cast<unsigned long long>(a.reportedAddress),
                static_cast<unsigned long long>(a.addressPrecision));
    for (const VkDeviceFaultVendorInfoEXT& v : vendor)
        NXLOG_E(kTag, "  vendor record: %s, code 0x%llx, data 0x%llx", v.description, static_cast<unsigned long long>(v.vendorFaultCode),
                static_cast<unsigned long long>(v.vendorFaultData));
}
}  // namespace

void Device::record_checkpoint(VkCommandBuffer cb, Checkpoint kind, const std::string* shader, const std::string* shader2, uint32_t a, uint32_t b,
                               uint32_t c, bool indirect) {
    Impl::CheckpointRing::Work w = {{}, a, b, c, kind, indirect, 0};
    if (shader) shader->copy(w.shader[0], sizeof w.shader[0]);
    if (shader2) shader2->copy(w.shader[1], sizeof w.shader[1]);
    vkCmdSetCheckpointNV(cb, reinterpret_cast<const void*>(static_cast<uintptr_t>(impl_->checkpoints->put(w))));
}

// Runs while other threads may hold any of the device's locks: it takes none and never waits for the GPU.
void Device::report_lost(const char* operation) {
    NXLOG_E(kTag, "the Vulkan device was lost in %s; GPU work stops here", operation ? operation : "Vulkan");
    if (checkpoint_level_) report_checkpoints(*impl_->checkpoints, queue_);
    else NXLOG_E(kTag, "no GPU checkpoints: %s", props_.vendorID == 0x10de ? "switched off by [gfx] gpu_checkpoints, or this driver does not offer them" : "not an NVIDIA card");
    if (const auto more = lost_report_.load(std::memory_order_acquire)) {
        const std::string text = more();
        for (size_t at = 0; at < text.size();) {
            const size_t end = std::min(text.find('\n', at), text.size());
            NXLOG_E(kTag, "%s", text.substr(at, end - at).c_str());
            at = end + 1;
        }
    }
    if (features_.device_fault) report_fault(device_);
    else NXLOG_E(kTag, "driver fault report: not offered");
}

// ---- validation -------------------------------------------------------------------------------------------------------
ValidationStats Device::validation_stats() const {
    ValidationStats s;
    s.errors = impl_->errors.load();
    s.warnings = impl_->warnings.load();
    s.infos = impl_->infos.load();
    s.verbose = impl_->verbose.load();
    std::lock_guard<std::mutex> lk(impl_->first_error_mu);
    s.first_error = impl_->first_error;
    return s;
}

void Device::validation_reset() {
    impl_->errors = impl_->warnings = impl_->infos = impl_->verbose = 0;
    std::lock_guard<std::mutex> lk(impl_->first_error_mu);
    impl_->first_error.clear();
}

void Device::set_name(VkObjectType type, uint64_t handle, const char* name) {
    if (!debug_utils_ || !name) return;
    VkDebugUtilsObjectNameInfoEXT ni = {VK_STRUCTURE_TYPE_DEBUG_UTILS_OBJECT_NAME_INFO_EXT};
    ni.objectType = type;
    ni.objectHandle = handle;
    ni.pObjectName = name;
    vkSetDebugUtilsObjectNameEXT(device_, &ni);
}

// ---- images -----------------------------------------------------------------------------------------------------------
FormatCheckStats Device::format_check_stats() const {
    return {impl_->fmt_checks.load(), impl_->fmt_hits.load(), impl_->fmt_rejected.load()};
}

bool Device::image_supported(const ImageDesc& d, std::string* why) {
    auto no = [&](const std::string& m) {
        if (why) *why = m;
        return false;
    };
    char fmtbuf[48];
    std::snprintf(fmtbuf, sizeof fmtbuf, "format %d", static_cast<int>(d.format));
    if (d.format == VK_FORMAT_UNDEFINED) return no("VK_FORMAT_UNDEFINED");
    if (!d.width || !d.height || !d.depth || !d.mip_levels || !d.array_layers) return no("a zero image dimension");
    if (is_astc(d.format) && !features_.astc_ldr) return no(std::string(fmtbuf) + ": ASTC, textureCompressionASTC_LDR is not available on " + props_.deviceName);
    if (is_bc(d.format) && !features_.bc) return no(std::string(fmtbuf) + ": BC, textureCompressionBC is not available on " + props_.deviceName);
    if (is_etc2(d.format) && !features_.etc2) return no(std::string(fmtbuf) + ": ETC2, textureCompressionETC2 is not available on " + props_.deviceName);

    const Impl::Key key{d.format, d.type, d.tiling, d.usage, d.flags};
    Impl::Val val;
    {
        std::lock_guard<std::mutex> lk(impl_->fmt_mu);
        auto it = impl_->fmt_cache.find(key);
        if (it != impl_->fmt_cache.end()) {
            val = it->second;
            impl_->fmt_hits++;
        } else {
            VkPhysicalDeviceImageFormatInfo2 info = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2};
            info.format = d.format;
            info.type = d.type;
            info.tiling = d.tiling;
            info.usage = d.usage;
            info.flags = d.flags;
            VkImageFormatProperties2 out = {VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2};
            val.result = vkGetPhysicalDeviceImageFormatProperties2(physical_, &info, &out);
            val.props = out.imageFormatProperties;
            impl_->fmt_checks++;
            impl_->fmt_cache.emplace(key, val);
        }
    }
    if (val.result != VK_SUCCESS) return no(std::string(fmtbuf) + ": vkGetPhysicalDeviceImageFormatProperties2 says " + std::to_string(val.result) + " for this type/tiling/usage/flags");
    if (d.width > val.props.maxExtent.width || d.height > val.props.maxExtent.height || d.depth > val.props.maxExtent.depth)
        return no(std::string(fmtbuf) + ": extent exceeds the device maximum");
    if (d.mip_levels > val.props.maxMipLevels) return no(std::string(fmtbuf) + ": more mip levels than the device allows");
    if (d.array_layers > val.props.maxArrayLayers) return no(std::string(fmtbuf) + ": more array layers than the device allows");
    if (!(val.props.sampleCounts & d.samples)) return no(std::string(fmtbuf) + ": sample count not supported");
    const uint32_t maxdim = std::max({d.width, d.height, d.type == VK_IMAGE_TYPE_3D ? d.depth : 1u});
    if (d.mip_levels > 1 + static_cast<uint32_t>(std::floor(std::log2(static_cast<double>(maxdim))))) return no(std::string(fmtbuf) + ": more mip levels than the image has");
    return true;
}

static int64_t allocation_bytes(VmaAllocator vma, VmaAllocation a) {
    VmaAllocationInfo info{};
    if (a) vmaGetAllocationInfo(vma, a, &info);
    return static_cast<int64_t>(info.size);
}

uint64_t Device::image_bytes(const Image& img) const { return static_cast<uint64_t>(allocation_bytes(vma_, img.allocation)); }

void Device::set_image_kind(Image& img, MemoryKind kind) {
    if (!img.image || img.kind == kind) return;
    const int64_t bytes = allocation_bytes(vma_, img.allocation);
    vk_gauge_kind_bytes(img.kind).sub(bytes);
    vk_gauge_kind_bytes(kind).add(bytes);
    img.kind = kind;
}

VkResult Device::create_image(const ImageDesc& d, Image* out, std::string* why) {
    std::string reason;
    if (!image_supported(d, &reason)) {
        impl_->fmt_rejected++;
        NXLOG_W(kTag, "image '%s' refused before creation: %s", d.name ? d.name : "?", reason.c_str());
        if (why) *why = reason;
        return VK_ERROR_FORMAT_NOT_SUPPORTED;
    }
    VkImageCreateInfo ci = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ci.flags = d.flags;
    ci.imageType = d.type;
    ci.format = d.format;
    ci.extent = {d.width, d.height, d.depth};
    ci.mipLevels = d.mip_levels;
    ci.arrayLayers = d.array_layers;
    ci.samples = d.samples;
    ci.tiling = d.tiling;
    ci.usage = d.usage;
    ci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    // [gfx] format_list (default on): a mutable image names the formats its views take. Without the list Turnip on Adreno 7xx (and Mali)
    // must assume any format of the class and store the image uncompressed (no UBWC / AFBC): the RGBA8 and sRGB render targets and the
    // 32-bit integer/float images. The views are the same either way (the list is exactly what format_view_ok allows).
    static const bool fmt_list_on = config_get_bool("gfx", "format_list", true);
    VkImageFormatListCreateInfo fl = {VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO};
    if (fmt_list_on && d.view_format_count && (d.flags & VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT)) {
        fl.viewFormatCount = d.view_format_count;
        fl.pViewFormats = d.view_formats;
        ci.pNext = &fl;
    }
    VmaAllocationCreateInfo ai = {};
    ai.usage = VMA_MEMORY_USAGE_AUTO;
    ai.memoryTypeBits = ordinary_memory_types_;
    Image img;
    VkImage handle = VK_NULL_HANDLE;
    VmaAllocation alloc = nullptr;
    VkResult r = vmaCreateImage(vma_, &ci, &ai, &handle, &alloc, nullptr);
    if (r != VK_SUCCESS) {
        if (why) *why = "vmaCreateImage failed (" + std::to_string(r) + ")";
        return r;
    }
    vk_gauge_images().add(1);
    {   // very large images are worth a line: they decide the process' memory footprint
        VmaAllocationInfo inf{};
        vmaGetAllocationInfo(vma_, alloc, &inf);
        if (inf.size >= (256ull << 20))
            NXLOG_I(kTag, "large image '%s': %ux%ux%u, %u levels, %u layers, format %d, %llu MB", d.name ? d.name : "?", d.width, d.height, d.depth,
                    d.mip_levels, d.array_layers, static_cast<int>(d.format), static_cast<unsigned long long>(inf.size >> 20));
    }
    if (compression_query_ && (d.usage & (VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT)) && d.width >= 64) {
        // [prof] image_compression = 1: whether the driver compresses each render target (VK_EXT_image_compression_control), counted per format
        VkImageSubresource2KHR sub = {VK_STRUCTURE_TYPE_IMAGE_SUBRESOURCE_2_KHR};
        const VkImageAspectFlags asp = aspect_of(d.format);
        sub.imageSubresource = {(asp & VK_IMAGE_ASPECT_DEPTH_BIT) ? static_cast<VkImageAspectFlags>(VK_IMAGE_ASPECT_DEPTH_BIT) : asp, 0, 0};
        VkImageCompressionPropertiesEXT cp = {VK_STRUCTURE_TYPE_IMAGE_COMPRESSION_PROPERTIES_EXT};
        VkSubresourceLayout2KHR lay = {VK_STRUCTURE_TYPE_SUBRESOURCE_LAYOUT_2_KHR, &cp};
        vkGetImageSubresourceLayout2EXT(device_, handle, &sub, &lay);
        static std::atomic<int> told{0};
        if (told.fetch_add(1) < 400)
            NXLOG_I(kTag, "image compression: %ux%ux%u format %d usage 0x%x flags 0x%x list %u: %s", d.width, d.height, d.array_layers, static_cast<int>(d.format),
                    static_cast<unsigned>(d.usage), static_cast<unsigned>(d.flags), ci.pNext ? d.view_format_count : 0u,
                    cp.imageCompressionFlags == VK_IMAGE_COMPRESSION_DISABLED_EXT ? "UNCOMPRESSED" : "compressed");
    }
    img.image = handle;
    img.allocation = alloc;
    img.format = d.format;
    img.extent = ci.extent;
    img.mip_levels = d.mip_levels;
    img.array_layers = d.array_layers;
    if (d.create_view) {
        VkImageViewCreateInfo vi = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        vi.image = handle;
        vi.format = d.format;
        if (d.type == VK_IMAGE_TYPE_3D) vi.viewType = VK_IMAGE_VIEW_TYPE_3D;
        else if (d.type == VK_IMAGE_TYPE_1D) vi.viewType = d.array_layers > 1 ? VK_IMAGE_VIEW_TYPE_1D_ARRAY : VK_IMAGE_VIEW_TYPE_1D;
        else if (d.flags & VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT) vi.viewType = d.array_layers > 6 ? VK_IMAGE_VIEW_TYPE_CUBE_ARRAY : VK_IMAGE_VIEW_TYPE_CUBE;
        else vi.viewType = d.array_layers > 1 ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D;
        vi.subresourceRange = {aspect_of(d.format), 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS};
        r = vkCreateImageView(device_, &vi, nullptr, &img.view);
        if (r != VK_SUCCESS) {
            vmaDestroyImage(vma_, handle, alloc);
            vk_gauge_images().sub(1);
            if (why) *why = "vkCreateImageView failed (" + std::to_string(r) + ")";
            return r;
        }
        vk_gauge_image_views().add(1);
    }
    set_name(VK_OBJECT_TYPE_IMAGE, reinterpret_cast<uint64_t>(handle), d.name);
    img.kind = d.kind;
    vk_gauge_kind_bytes(img.kind).add(allocation_bytes(vma_, alloc));
    *out = img;
    return VK_SUCCESS;
}

void Device::destroy_image(Image& img) {
    if (img.view) { vkDestroyImageView(device_, img.view, nullptr); vk_gauge_image_views().sub(1); }
    if (img.image) {
        vk_gauge_kind_bytes(img.kind).sub(allocation_bytes(vma_, img.allocation));
        vmaDestroyImage(vma_, img.image, img.allocation);
        vk_gauge_images().sub(1);
    }
    img = Image{};
}

// ---- buffers ----------------------------------------------------------------------------------------------------------
VkResult Device::create_buffer(VkDeviceSize size, VkBufferUsageFlags usage, MemoryUse use, Buffer* out, const char* name) {
    VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bi.size = size;
    bi.usage = usage;
    bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    VmaAllocationCreateInfo ai = {};
    ai.usage = VMA_MEMORY_USAGE_AUTO;
    ai.memoryTypeBits = ordinary_memory_types_;
    if (use == MemoryUse::Upload) ai.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
    if (use == MemoryUse::Readback) ai.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
    if (use == MemoryUse::Shadow) {     // [nvn] pool_copy: host memory the GPU reads in place (no userptr), cached when the device has it
        ai.usage = VMA_MEMORY_USAGE_AUTO_PREFER_HOST;
        ai.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
        ai.requiredFlags = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        ai.preferredFlags = VK_MEMORY_PROPERTY_HOST_CACHED_BIT;
    }
    VmaAllocationInfo info = {};
    Buffer b;
    VkResult r = VK_ERROR_OUT_OF_DEVICE_MEMORY;
    if (use == MemoryUse::Shadow) {
        // [gfx] shadow_block_mb (default 64; 0: VMA's shared blocks of the memory type, as before): shadows come out of blocks of their
        // own, a VMA pool of the memory type they would get anyway. The shared blocks are 256 MiB and VMA holds the memory type's lock
        // while it allocates one, which under Proton takes tens of ms (the kernel driver clears the pages): a thread making shadows
        // ahead of use ([nvn] pool_copy_spare_mb) would stall every other host-visible allocation of the render thread meanwhile.
        // A buffer larger than a block, or one the pool cannot give, takes the shared path below.
        VmaPool pool = VK_NULL_HANDLE;
        {
            std::lock_guard<std::mutex> lk(impl_->shadow_mu);
            if (!impl_->shadow_tried) {
                impl_->shadow_tried = true;
                const VkDeviceSize block = static_cast<VkDeviceSize>(std::clamp<int64_t>(config_get_int("gfx", "shadow_block_mb", 64), 0, 1024)) << 20;
                uint32_t type = 0;
                VmaPoolCreateInfo pci = {};
                if (block && vmaFindMemoryTypeIndexForBufferInfo(vma_, &bi, &ai, &type) == VK_SUCCESS) {
                    pci.memoryTypeIndex = type;
                    pci.blockSize = block;
                    if (vmaCreatePool(vma_, &pci, &impl_->shadow_pool) != VK_SUCCESS) impl_->shadow_pool = VK_NULL_HANDLE;
                }
                impl_->shadow_block = impl_->shadow_pool ? block : 0;
                if (impl_->shadow_pool)
                    NXLOG_I("vk", "shadow buffers (pool_copy): blocks of %llu MiB of their own, memory type %u (shadow_block_mb)",
                            static_cast<unsigned long long>(block >> 20), static_cast<unsigned>(type));
                else
                    NXLOG_I("vk", "shadow buffers (pool_copy): in the allocator's shared blocks (%s)", block ? "no pool could be made" : "shadow_block_mb = 0");
            }
            if (size <= impl_->shadow_block) pool = impl_->shadow_pool;
        }
        if (pool) {
            VmaAllocationCreateInfo pa = ai;
            pa.pool = pool;
            r = vmaCreateBuffer(vma_, &bi, &pa, &b.buffer, &b.allocation, &info);
            if (r != VK_SUCCESS) b = Buffer{};
        }
    }
    if (r != VK_SUCCESS) r = vmaCreateBuffer(vma_, &bi, &ai, &b.buffer, &b.allocation, &info);
    if (r != VK_SUCCESS) return r;
    vk_gauge_buffers().add(1);
    if (use == MemoryUse::Shadow) {     // the memory the shadows got, once (which heap and whether cached decides their CPU and GPU cost)
        static std::atomic<bool> logged{false};
        if (!logged.exchange(true)) {
            VkMemoryPropertyFlags mp = 0;
            vmaGetAllocationMemoryProperties(vma_, b.allocation, &mp);
            NXLOG_I("vk", "shadow buffers (pool_copy): memory type %u, flags 0x%x (%s%s%s)", static_cast<unsigned>(info.memoryType), static_cast<unsigned>(mp),
                    (mp & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) ? "device-local " : "", (mp & VK_MEMORY_PROPERTY_HOST_CACHED_BIT) ? "host-cached" : "write-combined",
                    (mp & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) ? ", coherent" : "");
        }
    }
    if (use == MemoryUse::Upload || use == MemoryUse::Readback || use == MemoryUse::Shadow) {      // S34: where host-visible buffers live (device-local host-visible = resizable BAR, else system memory)
        static std::atomic<int> logged{0};
        VkMemoryPropertyFlags mp = 0;
        vmaGetAllocationMemoryProperties(vma_, b.allocation, &mp);
        const bool dl = (mp & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) != 0;
        static std::atomic<uint64_t> n_dl{0}, n_sys{0}, b_dl{0}, b_sys{0};
        (dl ? n_dl : n_sys).fetch_add(1);
        (dl ? b_dl : b_sys).fetch_add(size);
        if (logged.load() < 6 || (size >= (8u << 20) && logged.load() < 40)) {
            logged.fetch_add(1);
            NXLOG_D("vk", "host-visible buffer %s: %llu KiB in %s memory (flags 0x%x); so far %llu in device-local (%llu MiB), %llu in system memory (%llu MiB)", name ? name : "?",
                    static_cast<unsigned long long>(size >> 10), dl ? "device-local" : "system", static_cast<unsigned>(mp), static_cast<unsigned long long>(n_dl.load()),
                    static_cast<unsigned long long>(b_dl.load() >> 20), static_cast<unsigned long long>(n_sys.load()), static_cast<unsigned long long>(b_sys.load() >> 20));
        }
    }
    b.size = size;
    b.mapped = info.pMappedData;
    b.kind = use == MemoryUse::Upload ? MemoryKind::Upload : use == MemoryUse::Shadow ? MemoryKind::PoolCopy : MemoryKind::Other;
    vk_gauge_kind_bytes(b.kind).add(static_cast<int64_t>(info.size));
    set_name(VK_OBJECT_TYPE_BUFFER, reinterpret_cast<uint64_t>(b.buffer), name);
    *out = b;
    return VK_SUCCESS;
}

VkMemoryPropertyFlags Device::memory_flags(const Buffer& b) const {
    VkMemoryPropertyFlags mp = 0;
    if (b.allocation) vmaGetAllocationMemoryProperties(vma_, b.allocation, &mp);
    return mp;
}

void Device::destroy_buffer(Buffer& b) {
    if (b.buffer) {
        vk_gauge_kind_bytes(b.kind).sub(allocation_bytes(vma_, b.allocation));
        vmaDestroyBuffer(vma_, b.buffer, b.allocation);
        vk_gauge_buffers().sub(1);
    }
    b = Buffer{};
}

void Device::flush_buffer(const Buffer& b) {
    if (b.allocation) vmaFlushAllocation(vma_, b.allocation, 0, VK_WHOLE_SIZE);
}

void Device::invalidate_buffer(const Buffer& b) {
    if (b.allocation) vmaInvalidateAllocation(vma_, b.allocation, 0, VK_WHOLE_SIZE);
}

// The window's native surface was replaced (Android: back from the background, the old ANativeWindow is abandoned). The new surface is
// made first, so a failure keeps the old handle valid.
bool Device::replace_surface() {
    if (!owns_platform_surface_) return false;
    if (surface_ && !platform::surface_replaceable()) {   // a desktop window takes no second surface beside the lost one
        destroy_window_surface(instance_, reinterpret_cast<uint64_t>(surface_));
        surface_ = VK_NULL_HANDLE;
    }
    uint64_t s = 0;
    if (!create_window_surface(instance_, &s)) return false;
    if (surface_) destroy_window_surface(instance_, reinterpret_cast<uint64_t>(surface_));
    surface_ = reinterpret_cast<VkSurfaceKHR>(s);
    return true;
}

// ---- one-shot submit, idle, stats -------------------------------------------------------------------------------------
bool Device::submit_once(const std::function<void(VkCommandBuffer)>& fn) {
    if (device_lost()) return false;
    std::lock_guard<std::mutex> lk(impl_->once_mu); WorkInflight inflight;   // vk_work_track.h
    VkCommandBufferAllocateInfo ai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    ai.commandPool = impl_->once_pool;
    ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    ai.commandBufferCount = 1;
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    if (vkAllocateCommandBuffers(device_, &ai, &cmd) != VK_SUCCESS) return false;
    vk_gauge_command_buffers().add(1);
    VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(cmd, &bi);
    fn(cmd);
    vkEndCommandBuffer(cmd);
    VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO};
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cmd;
    VkResult result;
    {
        std::lock_guard<std::mutex> ql(queue_mutex_);
        result = vkQueueSubmit(queue_, 1, &si, impl_->once_fence);
    }
    note_result(result, "vkQueueSubmit (one-shot)");
    if (result == VK_SUCCESS) {
        result = vkWaitForFences(device_, 1, &impl_->once_fence, VK_TRUE, UINT64_MAX);
        note_result(result, "vkWaitForFences (one-shot)");
    }
    if (!device_lost()) vkResetFences(device_, 1, &impl_->once_fence);
    vkFreeCommandBuffers(device_, impl_->once_pool, 1, &cmd);
    vk_gauge_command_buffers().sub(1);
    return result == VK_SUCCESS;
}

void Device::wait_idle() {
    if (device_lost()) return;
    if (auto fn = before_idle_.load()) fn();
    std::lock_guard<std::mutex> ql(queue_mutex_);
    const VkResult result = vkDeviceWaitIdle(device_);
    note_result(result, "vkDeviceWaitIdle");
}

Device::MemoryStats Device::memory_stats() {
    const VkPhysicalDeviceMemoryProperties* mp = nullptr;
    vmaGetMemoryProperties(vma_, &mp);
    VmaBudget heaps[VK_MAX_MEMORY_HEAPS] = {};
    vmaGetHeapBudgets(vma_, heaps);
    MemoryStats m;
    for (uint32_t i = 0; i < mp->memoryHeapCount; ++i) {
        const VmaStatistics& s = heaps[i].statistics;
        m.allocations += s.allocationCount;
        m.blocks += s.blockCount;
        m.bytes += s.allocationBytes;
        m.block_bytes += s.blockBytes;
    }
    return m;
}

}  // namespace nxrt::gfx
