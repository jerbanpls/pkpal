// SPDX-License-Identifier: GPL-3.0-or-later
// Frame generation on Android (framegen.h): the setting, the library, which model runs, and the images shared with it.
#if defined(__ANDROID__)   // the source glob also hands this file to desktop builds: compile it to nothing there
#include "framegen_internal.h"

#include <dlfcn.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <mutex>

#include "nxrt/extras.h"
#include "nxrt/host_device.h"
#include "nxrt/log.h"
#include "nxrt/notices.h"

namespace nxrt::extras::framegen {
namespace {

std::atomic<bool> g_refused{false}, g_gameplay{false};
std::atomic<int> g_allowed{-1};            // generated frames per real one the frame cap leaves room for; -1: no cap seen yet
std::atomic<double> g_ratio{0.0};          // shown / real over the last measured stretch; 0: none generated
std::mutex g_status_mu;
std::string g_status;

// The settings of this start: changes to them apply after a restart, and one session never mixes two choices.
const UpscaleSettings& cfg() {
    static const UpscaleSettings u = settings().upscale;
    return u;
}
lossless::Wish wish() { return static_cast<lossless::Wish>(std::clamp(cfg().frame_generation_model, 0, 2)); }

// The file's contents, read once: the settings rows ask before the game has a picture.
struct Read {
    bool ok = false;
    lossless::Contents contents;
    std::string why;
};
const Read& file() {
    static const Read r = [] {
        Read x;
        const std::string path = cfg().lossless_dll;
        if (path.empty()) x.why = "no Lossless.dll is chosen";
        else x.ok = lossless::inspect(path, &x.contents, &x.why);
        return x;
    }();
    return r;
}

// Starts that never came to a proven picture, counted per model beside the player's file. A driver or a damaged shader can end the
// whole process, which no error path sees: a model that did so twice in a row is passed over until the file, the wish or the size of
// the picture's motion search changes, or the setting was off for a start.
constexpr int kMaxStarts = 2;
std::string starts_path() { return cfg().lossless_dll + ".starts"; }
std::string starts_key() {
    struct stat st = {};
    if (stat(cfg().lossless_dll.c_str(), &st) != 0) return "none";
    return std::to_string(st.st_size) + ":" + std::to_string(st.st_mtime) + ":" + std::to_string(static_cast<int>(wish())) + ":" +
           std::to_string(cfg().frame_generation_flow);
}
void read_starts(int counts[3]) {
    counts[0] = counts[1] = counts[2] = 0;
    std::ifstream f(starts_path());
    std::string key;
    int a = 0, b = 0;
    if (f >> key >> a >> b && key == starts_key()) {
        counts[1] = a;
        counts[2] = b;
    }
}
void write_starts(lossless::Model m, bool begun) {
    int n[3];
    read_starts(n);
    n[static_cast<int>(m)] = begun ? n[static_cast<int>(m)] + 1 : 0;
    std::ofstream f(starts_path(), std::ios::trunc);
    f << starts_key() << ' ' << n[1] << ' ' << n[2] << '\n';
}

}  // namespace

bool wanted() {
    static const bool w = [] {
        const UpscaleSettings& u = cfg();
        if (!host_is_phone() || u.frame_generation <= 0) {
            if (!u.lossless_dll.empty()) unlink(starts_path().c_str());
            return false;
        }
        if (u.lossless_dll.empty()) {
            NXLOG_W(kTag, "[upscale] frame_generation is on but no Lossless.dll is chosen (lossless_dll): no frames are generated");
            set_status("Choose your Lossless.dll in the app's settings first.");
            return false;
        }
        return true;
    }();
    return w;
}

int configured_generated() { return std::clamp(cfg().frame_generation, 1, static_cast<int>(kMaxGenerated)); }
int allowed_generated() {
    const int a = g_allowed.load(std::memory_order_relaxed);
    return a < 0 ? configured_generated() : std::min(a, configured_generated());
}
bool running() { return wanted() && !g_refused.load(std::memory_order_relaxed); }

int fit(double real_cap, double top_hz) {
    if (!running()) return 1;
    int room = configured_generated();
    if (real_cap > 0 && top_hz > 0) room = std::clamp(static_cast<int>(top_hz / real_cap + 0.02) - 1, 0, room);
    if (g_allowed.exchange(room, std::memory_order_relaxed) != room) {
        if (room == 0) {
            NXLOG_W(kTag, "the frame cap of %g fills the %g Hz screen: no room for generated frames (a lower cap makes some)", real_cap, top_hz);
            char text[160];
            std::snprintf(text, sizeof text, "No frames are generated: the frame rate limit of %.0f already fills the %.0f Hz screen. A lower limit makes room.", real_cap, top_hz);
            set_status(text);
            notices::post("framegen", text, 8.0);
        } else NXLOG_I(kTag, "%dx: frame cap %g on a %g Hz screen", 1 + room, real_cap, top_hz);
    }
    return 1 + room;
}

void gameplay(bool active) { g_gameplay.store(active, std::memory_order_relaxed); }
bool in_gameplay() { return g_gameplay.load(std::memory_order_relaxed); }

void note_rate(double real, double shown) { g_ratio.store(real > 0 && shown > real ? shown / real : 0.0, std::memory_order_relaxed); }
bool shown_fps(double real_fps, double* shown) {
    const double r = g_ratio.load(std::memory_order_relaxed);
    if (r <= 1.0 || !in_gameplay()) return false;
    *shown = real_fps * r;
    return true;
}

void set_status(const std::string& text) {
    std::lock_guard<std::mutex> lk(g_status_mu);
    g_status = text;
}
std::string status() {
    std::lock_guard<std::mutex> lk(g_status_mu);
    return g_status;
}

void available(bool* v40, bool* v31) {
    const Read& r = file();
    *v40 = r.ok && r.contents.v40();
    *v31 = r.ok && r.contents.v31();
}

// ---- Session ------------------------------------------------------------------------------------------------------------------------------
Session::~Session() {
    if (thread_.joinable()) thread_.join();
    if (context_ >= 0) lib_.destroy_context(context_);
    if (model_ != lossless::Model::None) lib_.shutdown();
    free_images();
    // the library itself stays loaded: it may hold thread-local state of threads that still run
}

void Session::start(VkExtent2D extent) {
    if (thread_.joinable()) thread_.join();
    extent_ = extent;
    state_.store(State::Starting, std::memory_order_release);
    thread_ = std::thread([this] {
        log_set_thread_name("framegen-start");
        run();
    });
}

void Session::ready() {
    State s = State::Starting;                    // refused meanwhile: it stays so
    state_.compare_exchange_strong(s, State::Ready, std::memory_order_acq_rel);
}

void Session::drop() {
    if (thread_.joinable()) thread_.join();
    if (context_ >= 0) {
        lib_.wait(context_, 1000ull * 1000 * 1000);
        lib_.destroy_context(context_);
    }
    context_ = -1;
    free_images();
    if (state() == State::Ready) return state_.store(State::Idle, std::memory_order_release);
    if (state() == State::Failed && model_ != lossless::Model::None) {       // for good: nothing of the library's stays on the GPU
        lib_.shutdown();
        model_ = lossless::Model::None;
    }
}

void Session::fail(const std::string& why) {
    if (state_.exchange(State::Failed, std::memory_order_acq_rel) == State::Failed) return;
    g_refused.store(true, std::memory_order_relaxed);
    note_rate(0, 0);
    if (model_ != lossless::Model::None) write_starts(model_, false);     // it ended in an error, not in a crash
    NXLOG_W(kTag, "frame generation is off for this session: %s", why.c_str());
    set_status("Off for this session: " + why);
    notices::post("framegen", "Frame generation is off: " + why, 8.0);
}

void Session::frames_shown(uint64_t n) {
    shown_ += n;
    if (proven_ || shown_ < 120) return;
    proven_ = true;
    write_starts(model_, false);
}

bool Session::load(std::string* why) {
    if (handle_) return true;
    handle_ = dlopen("libbloodframe.so", RTLD_NOW | RTLD_LOCAL);
    if (!handle_) {
        const char* e = dlerror();
        NXLOG_W(kTag, "libbloodframe.so: %s", e ? e : "not loaded");
        *why = "this build of the app has no frame generation library";
        return false;
    }
    bool ok = true;
    const auto get = [&](auto* fn, const char* name) {
        *fn = reinterpret_cast<std::remove_reference_t<decltype(*fn)>>(dlsym(handle_, name));
        ok = ok && *fn;
    };
    get(&lib_.init, "bb_lsfg_init_v2");
    get(&lib_.create_context, "bb_lsfg_create_context");
    get(&lib_.present, "bb_lsfg_present");
    get(&lib_.wait, "bb_lsfg_wait");
    get(&lib_.destroy_context, "bb_lsfg_destroy_context");
    get(&lib_.shutdown, "bb_lsfg_shutdown");
    get(&lib_.shader_set, "bb_lsfg_shader_set");
    get(&lib_.diagnostics, "bb_lsfg_diagnostics");
    if (!ok) *why = "the frame generation library is not the one this build expects";
    return ok;
}

void Session::run() {
    std::string why;
    const Read& f = file();
    if (!f.ok) return fail("the chosen Lossless.dll does not work: " + f.why);
    const auto order = lossless::order(f.contents, wish());
    NXLOG_I(kTag, "Lossless.dll: LSFG 4.0 %s, LSFG 3.1 SPIR-V half %s, full %s, DXBC %s; asked for %s", f.contents.v40() ? "yes" : "no",
            f.contents.v31_half_missing ? "no" : "yes", f.contents.v31_full_missing ? "no" : "yes", f.contents.v31_dxbc_missing ? "no" : "yes",
            wish() == lossless::Wish::Auto ? "the best" : lossless::model_name(static_cast<lossless::Model>(wish())));
    if (order[0] == lossless::Model::None) return fail("the chosen Lossless.dll does not work: " + lossless::lacking(f.contents));
    if (!load(&why)) return fail(why);
    if (model_ != lossless::Model::None) {        // started before, for another picture size
        if (try_model(model_, &why)) return ready();
        return fail(why);
    }
    int starts[3];
    read_starts(starts);
    std::string all;
    for (const lossless::Model m : order) {
        if (m == lossless::Model::None) continue;
        if (starts[static_cast<int>(m)] >= kMaxStarts) why = "the game ended while it started the last times";
        else if (try_model(m, &why)) return ready();
        NXLOG_W(kTag, "%s does not run: %s", lossless::model_name(m), why.c_str());
        all += (all.empty() ? "" : "; ") + std::string(lossless::model_name(m)) + ": " + why;
    }
    fail(all);
}

bool Session::try_model(lossless::Model m, std::string* why) {
    char err[512] = {};
    const auto t0 = std::chrono::steady_clock::now();
    if (model_ == lossless::Model::None) {
        VkPhysicalDeviceIDProperties id = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES};
        VkPhysicalDeviceProperties2 p = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &id};
        vkGetPhysicalDeviceProperties2(dev_.physical(), &p);
        const std::string path = cfg().lossless_dll;
        BbLsfgConfigV2 c = {};
        c.struct_size = sizeof c;
        c.version = BB_LSFG_CONFIG_VERSION;
        c.backend = m == lossless::Model::V40 ? BB_LSFG_BACKEND_LSFG4 : BB_LSFG_BACKEND_LSFG;
        c.config.vk_get_instance_proc_addr = reinterpret_cast<void*>(vkGetInstanceProcAddr);
        c.config.dll_path = path.c_str();
        std::memcpy(c.config.device_uuid, id.deviceUUID, sizeof c.config.device_uuid);
        std::memcpy(c.config.driver_uuid, id.driverUUID, sizeof c.config.driver_uuid);
        c.config.flow_scale = static_cast<float>(std::clamp(cfg().frame_generation_flow, 25, 100)) / 100.f;
        c.config.performance = 1;                 // 3.1's light model: a phone's GPU has the game to draw as well
        c.config.generation_count = static_cast<int32_t>(generated_);
        c.config.shared_format = kFormat;
        c.config.fp16 = 1;
        write_starts(m, true);
        if (lib_.init(&c, &info_, err, sizeof err) != 0) {
            write_starts(m, false);
            *why = *err ? err : "the library gave no reason";
            return false;
        }
        model_ = m;
        shown_ = 0;
        proven_ = false;
    }
    const auto give_up = [&] {
        if (context_ >= 0) lib_.destroy_context(context_);
        context_ = -1;
        free_images();
        lib_.shutdown();
        write_starts(m, false);
        model_ = lossless::Model::None;
        return false;
    };
    for (Shared& s : in)
        if (!make(&s, info_.input_ahb_usage, VK_IMAGE_USAGE_TRANSFER_DST_BIT, why)) return give_up();
    AHardwareBuffer* outs[kMaxGenerated] = {};
    for (uint32_t i = 0; i < generated_; ++i) {
        if (!make(&out[i], info_.output_ahb_usage, VK_IMAGE_USAGE_TRANSFER_SRC_BIT, why)) return give_up();
        outs[i] = out[i].buffer;
    }
    context_ = lib_.create_context(in[0].buffer, in[1].buffer, outs, generated_, extent_.width, extent_.height, kFormat, err, sizeof err);
    if (context_ < 0) {
        *why = *err ? err : "the library made no context";
        return give_up();
    }
    char reason[384] = {}, diag[768] = {};
    const int set = lib_.shader_set(reason, sizeof reason);
    lib_.diagnostics(diag, sizeof diag);
    static constexpr const char* kSets[] = {"SPIR-V half precision", "SPIR-V full precision", "DXBC translated"};
    const std::string shaders = set >= 0 && set < 3 ? kSets[set] : "?";
    const int flow = std::clamp(cfg().frame_generation_flow, 25, 100);
    NXLOG_I(kTag, "%s runs with %s shaders (%s), %ux%u, %ux, motion search %d%%, ready after %.1f s", lossless::model_name(m), shaders.c_str(), reason,
            extent_.width, extent_.height, 1 + generated_, flow, std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
    NXLOG_I(kTag, "%s", diag);
    set_status(std::string("Running: ") + lossless::model_name(m) + ", " + shaders + " shaders");
    return true;
}

bool Session::make(Shared* s, uint64_t ahb_usage, VkImageUsageFlags usage, std::string* why) {
    const VkDevice vk = dev_.device();
    AHardwareBuffer_Desc d = {};
    d.width = extent_.width;
    d.height = extent_.height;
    d.layers = 1;
    d.format = AHARDWAREBUFFER_FORMAT_R8G8B8A8_UNORM;
    d.usage = ahb_usage;
    *why = "the picture buffers could not be made";
    if (AHardwareBuffer_allocate(&d, &s->buffer) != 0 || !s->buffer) { s->buffer = nullptr; return false; }
    VkAndroidHardwareBufferPropertiesANDROID hp = {VK_STRUCTURE_TYPE_ANDROID_HARDWARE_BUFFER_PROPERTIES_ANDROID};
    if (vkGetAndroidHardwareBufferPropertiesANDROID(vk, s->buffer, &hp) != VK_SUCCESS || !hp.memoryTypeBits) return false;
    VkExternalMemoryImageCreateInfo ei = {VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO};
    ei.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_ANDROID_HARDWARE_BUFFER_BIT_ANDROID;
    VkImageCreateInfo ci = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, &ei};
    ci.imageType = VK_IMAGE_TYPE_2D;
    ci.format = kFormat;
    ci.extent = {extent_.width, extent_.height, 1};
    ci.mipLevels = ci.arrayLayers = 1;
    ci.samples = VK_SAMPLE_COUNT_1_BIT;
    ci.tiling = VK_IMAGE_TILING_OPTIMAL;
    ci.usage = usage;
    ci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (vkCreateImage(vk, &ci, nullptr, &s->image) != VK_SUCCESS) { s->image = VK_NULL_HANDLE; return false; }
    VkMemoryDedicatedAllocateInfo ded = {VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO};
    ded.image = s->image;
    VkImportAndroidHardwareBufferInfoANDROID imp = {VK_STRUCTURE_TYPE_IMPORT_ANDROID_HARDWARE_BUFFER_INFO_ANDROID, &ded};
    imp.buffer = s->buffer;
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &imp};
    ai.allocationSize = hp.allocationSize;
    while (!(hp.memoryTypeBits & (1u << ai.memoryTypeIndex))) ++ai.memoryTypeIndex;
    if (vkAllocateMemory(vk, &ai, nullptr, &s->memory) != VK_SUCCESS) { s->memory = VK_NULL_HANDLE; return false; }
    return vkBindImageMemory(vk, s->image, s->memory, 0) == VK_SUCCESS;
}

void Session::free_images() {
    for (Shared* s : {&in[0], &in[1], &out[0], &out[1]}) {
        if (s->image) vkDestroyImage(dev_.device(), s->image, nullptr);
        if (s->memory) vkFreeMemory(dev_.device(), s->memory, nullptr);
        if (s->buffer) AHardwareBuffer_release(s->buffer);
        *s = {};
    }
}

}  // namespace nxrt::extras::framegen
#endif
