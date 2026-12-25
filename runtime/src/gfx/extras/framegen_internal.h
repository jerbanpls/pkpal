// SPDX-License-Identifier: GPL-3.0-or-later
// Between framegen.cpp and framegen_present.cpp. Android only.
#pragma once
#include <android/hardware_buffer.h>

#include <atomic>
#include <string>
#include <thread>

#include "../../../third_party/bloodframe/bb_lsfg.h"
#include "framegen.h"
#include "lossless_dll.h"

namespace nxrt::extras::framegen {

inline constexpr const char* kTag = "framegen";
inline constexpr uint32_t kMaxGenerated = 2;                         // 3x
inline constexpr VkFormat kFormat = VK_FORMAT_R8G8B8A8_UNORM;        // the shared images and the only swapchain format taken

struct Library {
    decltype(&bb_lsfg_init_v2) init = nullptr;
    decltype(&bb_lsfg_create_context) create_context = nullptr;
    decltype(&bb_lsfg_present) present = nullptr;
    decltype(&bb_lsfg_wait) wait = nullptr;
    decltype(&bb_lsfg_destroy_context) destroy_context = nullptr;
    decltype(&bb_lsfg_shutdown) shutdown = nullptr;
    decltype(&bb_lsfg_shader_set) shader_set = nullptr;
    decltype(&bb_lsfg_diagnostics) diagnostics = nullptr;
};

struct Shared {                                                      // an AHardwareBuffer as an image of our device
    AHardwareBuffer* buffer = nullptr;
    VkImage image = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
};

// The library with one context and its images, for one picture size. start() runs on a thread of its own (the models compile for
// seconds) while frames go on being presented; the images and the context are used only when it is Ready.
class Session {
public:
    enum class State : int { Idle, Starting, Ready, Failed };
    Session(gfx::Device& dev, uint32_t generated) : dev_(dev), generated_(generated) {}
    ~Session();
    State state() const { return state_.load(std::memory_order_acquire); }
    void start(VkExtent2D extent);                                   // from Idle
    void drop();                                                     // from Ready, nothing of ours or the library's in flight: back to Idle
    void fail(const std::string& why);                               // any thread: Failed for good, logged and told once
    void frames_shown(uint64_t n);                                   // generated frames that reached the screen's queue
    const Library& lib() const { return lib_; }
    int context() const { return context_; }
    VkExtent2D extent() const { return extent_; }
    uint32_t generated() const { return generated_; }
    Shared in[2], out[kMaxGenerated];

private:
    void run();
    void ready();
    bool load(std::string* why);
    bool try_model(lossless::Model m, std::string* why);
    bool make(Shared* s, uint64_t ahb_usage, VkImageUsageFlags usage, std::string* why);
    void free_images();
    gfx::Device& dev_;
    const uint32_t generated_;
    std::atomic<State> state_{State::Idle};
    std::thread thread_;
    Library lib_;
    void* handle_ = nullptr;
    lossless::Model model_ = lossless::Model::None;                  // the one the library is started for
    BbLsfgInfo info_{};
    int context_ = -1;
    VkExtent2D extent_{};
    uint64_t shown_ = 0;
    bool proven_ = false;
};

int configured_generated();                                          // 1 (2x) or 2 (3x), from the setting
int allowed_generated();                                             // what the frame cap leaves room for: 0 .. configured
bool in_gameplay();
void note_rate(double real, double shown);                           // for the counter; 0, 0: none generated
void set_status(const std::string& text);

}  // namespace nxrt::extras::framegen
