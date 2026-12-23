// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
// Quads whose draw arguments the GPU writes ([nvn] indirect_quads_gpu): a dispatch turns them into the arguments of
// an indexed triangle draw. Render thread only.
#pragma once

#include "nvn_cmd.h"
#include "nvn_compute_pipe.h"

namespace nxrt::nvn::be::gpu::replay {

struct QuadArgs : ComputePipe {
    gfx::Buffer index;       // the triangles of quads 0, 1, 2 ...: 32-bit indices for every such draw
    uint64_t draws = 0;

    // Ends the open pass and records the dispatch. True: *out names the VkDrawIndexedIndirectCommand made from the VkDrawIndirectCommand at
    // p.indirect_address, for a draw with `index`. False: *out is not ok.
    bool record(const P_DrawIndirect& p, BufRef* out);

  private:
    enum class State : uint8_t { New, Failed, IndexEmpty, Ready } state_ = State::New;
    void set_up();
    bool fill_index();
};
extern QuadArgs g_qa;
inline bool quad_args_gpu(const P_DrawIndirect& p, BufRef* out) { return g_qa.record(p, out); }

}  // namespace nxrt::nvn::be::gpu::replay
