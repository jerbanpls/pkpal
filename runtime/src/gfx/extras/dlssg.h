// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "nxrt/gfx.h"
namespace nxrt::extras {
struct OutputParams;
namespace dlssg {
// Simulation markers run on the game thread, scene capture on the render thread,
// and present markers on the queue that actually submits the swapchain image.
bool initialize(gfx::Device &);
bool ready();
// The effective multiplier for this session, including the rendered frame.
int multiplier();
void gameplay(bool active);
void simulation(uint32_t id);
void input(uint32_t id);
void submit(uint32_t id);
uint32_t render_id();
void scene(uint32_t id);
bool needs_capture();
void capture(gfx::Device &, VkCommandBuffer, VkImage, VkFormat, VkExtent3D);
void prepare(gfx::Device &, VkCommandBuffer, VkImage, VkFormat, VkExtent2D, const OutputParams &, bool repeat);
void before_present(uint32_t sim_id);
void after_present(uint32_t sim_id);
void reset_swapchain();
void release_images(gfx::Device &);
} // namespace dlssg
} // namespace nxrt::extras
