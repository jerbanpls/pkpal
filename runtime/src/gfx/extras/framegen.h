// SPDX-License-Identifier: GPL-3.0-or-later
// Frame generation on Android ([upscale] frame_generation with lossless_dll): Bloodframe (libbloodframe.so, a library of its own in the
// app package) runs the Lossless Scaling models from the player's own Lossless.dll and makes frames that go between two real ones.
//
// Off (the default) nothing of it exists: the library is not loaded, no memory is taken and the present path is the one without it.
// On, each real frame of gameplay is copied into a shared AHardwareBuffer before the overlay is drawn, the library fills the frames in
// between on a Vulkan device of its own, and they are shown at even times between the real ones, the overlay drawn again over each. Menus,
// loading, movies and pauses present as they do without it. Whatever fails, at the start or later, ends the generation for the session with
// a log line and a message; the game goes on.
//
// framegen.cpp: the setting, the library, the models and their shared images. framegen_present.cpp: the frames. Elsewhere than on
// Android the inline versions below answer "off".
#pragma once
#include <functional>
#include <memory>
#include <string>

#include "nxrt/gfx.h"

namespace nxrt::extras::framegen {

#if defined(__ANDROID__)
bool wanted();                    // the setting is on and names a file; fixed at the first call (the Vulkan device is made for it)
bool running();                   // wanted and not refused or failed since
// The frame cap's side (play_frame_cap.cpp): the real frames a second it allows (0: none) and the panel's top rate. Returns
// the shown frames per real one: as many as asked for that still fit the panel; 1 while off or without room.
int fit(double real_cap, double top_hz);
void gameplay(bool active);       // play mode's word, each frame: the picture is gameplay (no menu, no loading, no movie, not minimised)
bool shown_fps(double real_fps, double* shown);   // for the counter: false while no frames are generated
// One line for the settings: what runs, or why nothing does.
std::string status();
// What the chosen file has, for the settings rows (read once per start): LSFG 4.0, LSFG 3.1.
void available(bool* v40, bool* v31);
#else
inline bool wanted() { return false; }
inline bool running() { return false; }
inline int fit(double, double) { return 1; }
inline void gameplay(bool) {}
inline bool shown_fps(double, double*) { return false; }
inline std::string status() { return {}; }
inline void available(bool* v40, bool* v31) { *v40 = *v31 = false; }
#endif

// The renderer's part. A null Presenter is the present path without frame generation.
struct Image {                    // one swapchain image
    VkImage image = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    VkSemaphore render_done = VK_NULL_HANDLE;
};
using OverlayHook = std::function<void(const gfx::FrameInfo&)>;

class Presenter {
public:
    virtual ~Presenter() = default;
    static std::unique_ptr<Presenter> create(gfx::Device& dev, uint32_t slots);   // null: not wanted or refused (logged)

    // -- render thread, the submit thread drained
    virtual bool active() const = 0;             // false once it was refused or failed: the swapchain is the ordinary one again
    virtual uint32_t extra_images() const = 0;   // swapchain images on top of the ordinary number
    virtual bool take_rebuild() = 0;             // the swapchain has to be made again (once per reason)
    virtual void swapchain_gone() = 0;           // the GPU is idle and the swapchain goes: the shared images go with it
    virtual void swapchain_made(VkSwapchainKHR sc, VkFormat format, VkExtent2D extent, bool sdr, bool copy_target, std::vector<Image> images) = 0;
    // The finished picture of a real frame, before the overlay: true when this frame goes to the library; then record() after the overlay
    // and present() on the submit thread follow. image is in COLOR_ATTACHMENT_OPTIMAL before and after.
    virtual bool copy_real(uint32_t slot, VkCommandBuffer cmd, VkImage image) = 0;
    virtual void record(const gfx::FrameInfo& real, const OverlayHook& overlay) = 0;
    // The real frame's submission waits for `wait` (null: nothing) at the transfer stage and signals `signal`.
    struct Sync { VkSemaphore wait = VK_NULL_HANDLE, signal = VK_NULL_HANDLE; };
    virtual Sync sync(uint32_t slot) const = 0;

    // -- where the real frame was submitted, right after it, the queue lock not held: generates and presents the frames before it.
    // Returns when the real frame is to be shown (CLOCK_MONOTONIC nanoseconds; 0: as soon as it can be).
    virtual uint64_t present(uint32_t slot) = 0;
    virtual uint32_t next_present_id() = 0;
};

#if !defined(__ANDROID__)
inline std::unique_ptr<Presenter> Presenter::create(gfx::Device&, uint32_t) { return nullptr; }
#endif

}  // namespace nxrt::extras::framegen
