// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
// A compute pipeline over storage buffers: set 0, bindings 0 .. n - 1, and a block of push constants.
#pragma once

#include <array>
#include <span>

#include "nvn_gpu_internal.h"

namespace nxrt::nvn::be::gpu {

struct ComputePipe {
    static constexpr uint32_t kMaxBuffers = 8;
    VkDescriptorSetLayout set_layout = VK_NULL_HANDLE;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    VkPipeline pipe = VK_NULL_HANDLE;

    // False: something could not be made; what exists by then stays in the members for their owner to destroy.
    bool make(std::span<const uint32_t> spirv, uint32_t buffers, uint32_t push_bytes) {
        std::array<VkDescriptorSetLayoutBinding, kMaxBuffers> bindings = {};
        if (buffers > bindings.size()) return false;
        for (uint32_t i = 0; i < buffers; ++i)
            bindings[i] = {.binding = i, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .descriptorCount = 1, .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT};
        const VkDescriptorSetLayoutCreateInfo set_info = {
            .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = buffers, .pBindings = bindings.data()};
        const VkPushConstantRange push = {.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT, .size = push_bytes};
        const VkPipelineLayoutCreateInfo layout_info = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &set_layout,
                                                        .pushConstantRangeCount = push_bytes ? 1u : 0u, .pPushConstantRanges = &push};
        const VkShaderModuleCreateInfo code = {.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = spirv.size_bytes(), .pCode = spirv.data()};
        VkShaderModule shader = VK_NULL_HANDLE;
        if (vkCreateDescriptorSetLayout(vkdev(), &set_info, nullptr, &set_layout) || vkCreatePipelineLayout(vkdev(), &layout_info, nullptr, &layout) ||
            vkCreateShaderModule(vkdev(), &code, nullptr, &shader))
            return false;
        const VkComputePipelineCreateInfo info = {.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
                                                  .stage = {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT,
                                                            .module = shader, .pName = "main"},
                                                  .layout = layout};
        const VkResult made = vkCreateComputePipelines(vkdev(), VK_NULL_HANDLE, 1, &info, nullptr, &pipe);
        vkDestroyShaderModule(vkdev(), shader, nullptr);
        return made == VK_SUCCESS;
    }

    // A set of the submission over these buffers, one per binding. Null when none is left.
    VkDescriptorSet bind_set(Frame& f, std::span<const VkDescriptorBufferInfo> buffers) const {
        const VkDescriptorSet set = f.alloc_set(set_layout);
        if (!set) return set;
        const VkWriteDescriptorSet all = {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .descriptorCount = static_cast<uint32_t>(buffers.size()),
                                          .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = buffers.data()};   // runs on over the bindings
        vkUpdateDescriptorSets(vkdev(), 1, &all, 0, nullptr);
        return set;
    }

    // Records the dispatch, outside a pass; the barriers are the caller's. The compute pipeline, set 0 and the push constants change.
    template <class Push>
    void dispatch(VkCommandBuffer cb, VkDescriptorSet set, const Push& push, uint32_t x, uint32_t y = 1, uint32_t z = 1) const {
        vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pipe);
        vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, layout, 0, 1, &set, 0, nullptr);
        vkCmdPushConstants(cb, layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof push, &push);
        vkCmdDispatch(cb, x, y, z);
    }
};

}  // namespace nxrt::nvn::be::gpu
