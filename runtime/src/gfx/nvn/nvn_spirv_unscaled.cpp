// SPDX-License-Identifier: GPL-3.0-or-later
// spirv_unscaled_fetch (declaration and contract in nvn_spirv_patch.h).
//
// The translator's helpers for texelFetch coordinates and textureSize start with
//     float scale = support_buffer.render_scale[1 + i];     (or its absolute value)
//     if (scale == 1.0) return value;
// Where every scale is 1 the comparison is true. It is turned into 1.0 == 1.0, so the driver drops the buffer load and the scaled paths.
// Nothing else of the module changes: one operand word per helper, no new ids.
#include "nvn_spirv_patch.h"

#include <cstdint>
#include <cstring>
#include <unordered_map>
#include <vector>

namespace nxrt::nvn::be::gpu {

bool spirv_unscaled_fetch(const std::vector<uint32_t>& in, std::vector<uint32_t>& out) {
    enum : uint32_t { OpName = 5, OpExtInstImport = 11, OpExtInst = 12, OpConstant = 43, OpFunction = 54, OpVariable = 59, OpLoad = 61,
                      OpStore = 62, OpAccessChain = 65, OpFOrdEqual = 180, StorageFunction = 7, GlslFAbs = 4, One = 0x3f800000u, RenderScaleMember = 5 };
    struct Var { uint32_t stores = 0, value = 0, other_uses = 0; };
    if (in.size() < 5) return false;
    uint32_t table = 0, glsl = 0;
    std::unordered_map<uint32_t, uint32_t> constant;        // 32-bit constants: id -> word
    std::unordered_map<uint32_t, uint32_t> loaded_from;     // loads of the current function: id -> pointer
    std::unordered_map<uint32_t, bool> scale_ptr, scale;    // pointers to a render scale; values that are one, or its absolute value
    std::unordered_map<uint32_t, Var> vars;                 // the function's own variables
    std::vector<size_t> compares;                           // FOrdEqual with 1.0 as the second operand
    std::vector<size_t> found;
    const auto finish_function = [&] {
        for (const size_t at : compares) {
            uint32_t v = in[at + 3];
            if (const auto l = loaded_from.find(v); l != loaded_from.end())
                if (const auto it = vars.find(l->second); it != vars.end() && it->second.stores == 1 && !it->second.other_uses) v = it->second.value;
            if (scale.count(v)) found.push_back(at);
        }
        loaded_from.clear(); scale_ptr.clear(); scale.clear(); vars.clear(); compares.clear();
    };
    for (size_t i = 5; i < in.size();) {
        const uint32_t *w = &in[i], op = w[0] & 0xffffu, len = w[0] >> 16;
        if (!len || len > in.size() - i) return false;
        const auto is = [&](const char* s) { return std::strncmp(reinterpret_cast<const char*>(w + 2), s, (len - 2) * 4) == 0; };
        if (op == OpName && len >= 3 && is("support_buffer")) table = w[1];
        else if (op == OpExtInstImport && len >= 3 && is("GLSL.std.450")) glsl = w[1];
        else if (op == OpConstant && len == 4) constant[w[2]] = w[3];
        else if (op == OpFunction) finish_function();
        else if (op == OpVariable && len == 4 && w[3] == StorageFunction) vars[w[2]];
        else if (op == OpAccessChain && len == 6 && table && w[3] == table && constant.count(w[4]) && constant[w[4]] == RenderScaleMember) scale_ptr[w[2]] = true;
        else if (op == OpLoad && len >= 4) {
            if (scale_ptr.count(w[3])) scale[w[2]] = true;
            loaded_from[w[2]] = w[3];
        } else if (op == OpExtInst && len == 6 && glsl && w[3] == glsl && w[4] == GlslFAbs && scale.count(w[5])) scale[w[2]] = true;
        else if (op == OpStore && len >= 3 && vars.count(w[1])) { ++vars[w[1]].stores; vars[w[1]].value = w[2]; }
        else if (op == OpFOrdEqual && len == 5 && constant.count(w[4]) && constant[w[4]] == One) compares.push_back(i);
        else if (op == OpExtInst || op > OpFunction)
            for (uint32_t k = 1; k < len; ++k) if (const auto it = vars.find(w[k]); it != vars.end()) ++it->second.other_uses;   // passed on, or a literal: not followed
        i += len;
    }
    finish_function();
    if (found.empty()) return false;
    out = in;
    for (const size_t at : found) out[at + 3] = out[at + 4];
    return true;
}

}  // namespace nxrt::nvn::be::gpu
