// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
// QuadArgs: set-up, shared index buffer and recording; see nvn_quad_args.h.
#include "nvn_replay_internal.h"

namespace nxrt::nvn::be::gpu::replay {

#include "nvn_quad_args_shader.inc"

QuadArgs g_qa;

namespace {
// As in the shader, which also stops at 1024 instances. Chosen, not measured: far more particles than an effect shows, for 1.5 MiB of
// indices; garbage in both counts is 67 million quads at most.
constexpr uint32_t kMaxQuads = 65536;
using QuadIndices = std::array<uint32_t, 6>;
constexpr VkDeviceSize kIndexBytes = kMaxQuads * sizeof(QuadIndices);
}  // namespace

void QuadArgs::set_up() {
    const bool ok = make(kQuadArgsComp, 2, sizeof(uint32_t)) &&
                    device().create_buffer(kIndexBytes, VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, gfx::MemoryUse::GpuOnly, &index,
                                           "nvn quad indices") == VK_SUCCESS;
    state_ = ok ? State::IndexEmpty : State::Failed;
    if (ok) NXLOG_I(kTag, "indirect quads: the GPU makes the triangle arguments (at most %u quads a draw)", kMaxQuads);
    else NXLOG_W(kTag, "indirect quads: no pipeline or index buffer for GPU-made arguments, the CPU converts what it can read");
}

// Records the one copy into the index buffer, outside a pass. The split and the winding are those of bind_prim_indices.
bool QuadArgs::fill_index() {
    const UploadAlloc from = F->staging(kIndexBytes);
    if (!from) return false;
    QuadIndices quad = {0, 1, 2, 0, 2, 3};
    for (uint32_t k = 0; k < kMaxQuads; ++k) {
        std::memcpy(from.ptr + k * sizeof quad, quad.data(), sizeof quad);
        for (uint32_t& vertex : quad) vertex += 4;
    }
    const VkBufferCopy whole = {from.offset, 0, kIndexBytes};
    vkCmdCopyBuffer(F->cb, from.buffer, index.buffer, 1, &whole);
    state_ = State::Ready;
    return true;
}

bool QuadArgs::record(const P_DrawIndirect& p, BufRef* out) {
    *out = {};
    if (state_ == State::New) set_up();
    if (state_ == State::Failed) return false;

    const BufRef given = held_or_pool(p.indirect_address, sizeof(VkDrawIndirectCommand), kOutIndirect, false);
    if (!given.ok || given.offset % sizeof(uint32_t)) return false;
    const VkDeviceSize align = std::max<VkDeviceSize>(sizeof(uint32_t), device().properties().limits.minStorageBufferOffsetAlignment);
    const UploadAlloc made = F->upload(sizeof(VkDrawIndexedIndirectCommand), align);
    if (!made) return false;
    const VkDeviceSize skip = given.offset % align;     // the descriptor starts at the aligned place below the arguments
    const VkDescriptorBufferInfo buffers[] = {{given.buffer, given.offset - skip, skip + sizeof(VkDrawIndirectCommand)},
                                              {made.buffer, made.offset, sizeof(VkDrawIndexedIndirectCommand)}};
    const VkDescriptorSet set = bind_set(*F, buffers);
    if (!set) return false;

    // the arguments' writer (and the index copy) before the dispatch and the draw, the dispatch before the draw
    if (state_ == State::Ready) {
        end_pass_full_barrier();
    } else {
        end_pass();
        if (!fill_index()) return false;
        memory_barrier(F->cb);
    }
    dispatch(F->cb, set, static_cast<uint32_t>(skip / sizeof(uint32_t)), 1);
    g_cmd.bound_pipeline = VK_NULL_HANDLE;
    memory_barrier(F->cb);
    *out = {made.buffer, made.offset, made.size, true};
    return true;
}

}  // namespace nxrt::nvn::be::gpu::replay
