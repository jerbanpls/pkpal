// SPDX-License-Identifier: GPL-3.0-or-later
// spirv_frag_passes (declaration and contract in nvn_spirv_patch.h): the fragment shader rewrites in the order in which they help each other.
// The loops go first, so that the later passes see plain selections; the uniform reads are grouped once the code has its final place.
#include "nvn_spirv_patch.h"

#include <utility>

namespace nxrt::nvn::be::gpu {

bool spirv_frag_passes(const std::vector<uint32_t>& in, std::vector<uint32_t>& out) {
    std::vector<uint32_t> code, next;
    const std::vector<uint32_t>* cur = &in;
    const auto keep = [&](bool changed) {
        if (!changed) return;
        code = std::move(next);
        next.clear();
        cur = &code;
    };
    keep(spirv_frag_unloop(*cur, next));
    keep(spirv_frag_fetch_sink(*cur, next));
    keep(spirv_frag_shadow_loops(*cur, next));
    keep(spirv_frag_ubo_groups(*cur, next));
    if (cur == &in) return false;
    out = std::move(code);
    return true;
}

}  // namespace nxrt::nvn::be::gpu
