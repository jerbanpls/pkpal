// SPDX-License-Identifier: GPL-3.0-or-later
// spirv_frag_quad_warp (declaration and contract in nvn_spirv_patch.h): the game's warp operations in a fragment shader on a GPU that has
// no subgroup operations in the fragment stage (subgroupSupportedStages without the fragment bit). Mesa Turnip reports that for every
// Adreno without the fiber id register (a6xx up to a650 / a660: compute only, no quad operations); a fragment shader that votes or shuffles
// there stops the GPU (kgsl "GPU hang detected", device lost a few seconds after the first such draw).
//
// The translator writes three things in a fragment module (the 99,012 shaders of 2.0.1a: 4,590 fragment modules, no other subgroup
// operation or built-in in any of them):
//   - the shader translator's SHFL helpers: OpGroupNonUniformShuffle of a float from lane ^ 1, ^ 2 or ^ 3, the neighbours of the pixel
//     quad. With the FSWZADD sign table indexed by lane & 3 this is NVIDIA's derivative code (4,179 modules).
//   - SubgroupLocalInvocationId loads, in those helpers and for that table.
//   - Any / All votes around work a warp may skip together (411 modules); the predicates are constant buffer tests.
// Without subgroups the warp is the pixel quad, read through what the fragment stage always has:
//   - the lane is the pixel's place in its quad, (x & 1) | (y & 1) << 1 from FragCoord: Vulkan's quad layout and NVIDIA's (0 top left,
//     1 top right, 2 bottom left, 3 bottom right), the one OpGroupNonUniformQuadSwap has in spirv_subgroup32.
//   - a shuffle reads the neighbour's value with fine derivatives. For the two pixels of a row, with v' = isLeft ? -v : 0 and
//     v" = isLeft ? 0 : v, dFdxFine(v') is the left pixel's v and dFdxFine(v") the right pixel's (a difference against 0: exact, no
//     rounding); the same down a column with dFdyFine, and both in turn for the diagonal. Helper invocations take part, as in a quad swap.
//     A source lane outside the quad gives the lane's own value.
//   - a vote is the lane's own predicate. Not a vote over the quad: a neighbour that has left a loop keeps its last predicate in a
//     derivative, and a lane waiting for that vote would never leave.
#include "nvn_spirv_graph.h"
#include "nvn_spirv_patch.h"

#include <map>
#include <set>

namespace nxrt::nvn::be::gpu {
namespace {

enum : uint32_t {
    OpName = 5, OpEntryPoint = 15, OpCapability = 17, OpTypeVoid = 19, OpTypeBool = 20, OpTypeInt = 21, OpTypeFloat = 22, OpTypeVector = 23,
    OpTypePointer = 32, OpTypeForwardPointer = 39, OpConstant = 43, OpFunction = 54, OpFunctionCall = 57, OpVariable = 59, OpLoad = 61,
    OpCopyMemory = 63, OpAccessChain = 65, OpInBoundsAccessChain = 66, OpDecorate = 71, OpCompositeExtract = 81, OpCopyObject = 83,
    OpConvertFToU = 109, OpFNegate = 127, OpSelect = 169, OpIEqual = 170, OpShiftLeftLogical = 196, OpBitwiseOr = 197, OpBitwiseXor = 198,
    OpBitwiseAnd = 199, OpDPdxFine = 210, OpDPdyFine = 211,
    OpGroupNonUniformElect = 333, OpGroupNonUniformAll = 334, OpGroupNonUniformAny = 335, OpGroupNonUniformShuffle = 345,
    OpGroupNonUniformQuadSwap = 366,
    CapabilityDerivativeControl = 51, CapabilityGroupNonUniform = 61, CapabilityGroupNonUniformQuad = 68,
    DecorationBuiltIn = 11, StorageInput = 1, ModelFragment = 4,
    BuiltInFragCoord = 15, BuiltInSubgroupSize = 36, BuiltInSubgroupLocalInvocationId = 41, BuiltInSubgroupEqMask = 4416,
    BuiltInSubgroupLtMask = 4420,
};

using spv::Inst;

bool is_type_or_constant(uint32_t op) { return (op >= OpTypeVoid && op <= OpTypeForwardPointer) || (op >= 41 && op <= 52); }

// The first interface id of an OpEntryPoint: the word after its name (a nul-terminated string from word 3).
uint32_t interface_begin(const uint32_t* w, uint32_t len) {
    uint32_t k = 3;
    while (k < len && (w[k] & 0xff) && (w[k] & 0xff00) && (w[k] & 0xff0000) && (w[k] & 0xff000000)) k++;
    return k + 1;
}

}  // namespace

bool spirv_frag_quad_warp(const std::vector<uint32_t>& in, std::vector<uint32_t>& out, FragQuadRewrite* stats) {
    FragQuadRewrite st;
    if (stats) *stats = st;
    std::vector<Inst> insts;
    if (!spv::decode(in, insts)) return false;

    uint32_t model = ~0u, lane = 0, frag_coord = 0, t_float = 0, t_uint = 0, t_bool = 0, t_v4 = 0, p_in_v4 = 0;
    int entries = 0;
    size_t first_type = 0, first_function = 0, entry_at = 0;
    bool has_fine = false, sg_ops = false;
    std::map<uint32_t, uint32_t> uconst, fconst;   // value (bits) -> id of a 32-bit unsigned / float OpConstant
    std::map<uint32_t, uint32_t> var_type;         // Input variable -> its pointer type
    for (const Inst& n : insts) {
        const uint32_t* w = &in[n.at];
        if (!first_type && is_type_or_constant(n.op)) first_type = n.at;
        if (!first_function && n.op == OpFunction) first_function = n.at;
        switch (n.op) {
        case OpCapability: has_fine |= w[1] == CapabilityDerivativeControl; break;
        case OpEntryPoint: entries++, model = w[1], entry_at = n.at; break;
        case OpDecorate:
            if (n.len >= 4 && w[2] == DecorationBuiltIn) {
                const uint32_t b = w[3];
                if (b == BuiltInSubgroupLocalInvocationId) lane = w[1];
                else if (b == BuiltInFragCoord) frag_coord = w[1];
                else if ((b >= BuiltInSubgroupSize && b < BuiltInSubgroupLocalInvocationId) || (b >= BuiltInSubgroupEqMask && b <= BuiltInSubgroupLtMask))
                    st.unsupported = OpDecorate;   // the subgroup's shape or a lane mask: the translator reads none in a fragment module
            }
            break;
        case OpTypeBool: t_bool = w[1]; break;
        case OpTypeInt:
            if (n.len == 4 && w[2] == 32 && w[3] == 0) t_uint = w[1];
            break;
        case OpTypeFloat:
            if (w[2] == 32) t_float = w[1];
            break;
        case OpTypeVector:
            if (n.len == 4 && w[2] == t_float && t_float && w[3] == 4) t_v4 = w[1];
            break;
        case OpTypePointer:
            if (n.len == 4 && w[2] == StorageInput && w[3] == t_v4 && t_v4) p_in_v4 = w[1];
            break;
        case OpConstant:
            if (n.len == 4 && w[1] == t_uint && t_uint && !uconst.count(w[3])) uconst[w[3]] = w[2];
            if (n.len == 4 && w[1] == t_float && t_float && !fconst.count(w[3])) fconst[w[3]] = w[2];
            break;
        case OpVariable:
            if (n.len >= 4 && w[3] == StorageInput) var_type[w[2]] = w[1];
            break;
        case OpGroupNonUniformShuffle:
            if (n.len != 6 || w[1] != t_float || !t_float) st.unsupported = n.op;   // the helpers shuffle one 32-bit float
            sg_ops = true;
            break;
        case OpGroupNonUniformAll:
        case OpGroupNonUniformAny:
            if (n.len != 5) st.unsupported = n.op;
            sg_ops = true;
            break;
        case OpLoad:
            if (n.at > first_function && first_function && w[3] == lane && lane && w[1] != t_uint) st.unsupported = n.op;
            break;
        case OpFunctionCall:
        case OpCopyMemory:
        case OpAccessChain:
        case OpInBoundsAccessChain:
        case OpCopyObject:
            // the lane variable handed on as a pointer: only its loads are rewritten
            for (uint32_t k = 1; k < n.len && lane; k++)
                if (w[k] == lane) st.unsupported = n.op;
            break;
        default:
            if (n.op >= OpGroupNonUniformElect && n.op <= OpGroupNonUniformQuadSwap) st.unsupported = n.op, sg_ops = true;
        }
    }
    if (entries != 1 || model != ModelFragment || !first_type || !first_function || (!sg_ops && !lane)) return false;
    // FragCoord as the translator declares it (an Input vec4); a module without it gets one below
    if (frag_coord && (!p_in_v4 || var_type[frag_coord] != p_in_v4)) st.unsupported = OpVariable;
    if (st.unsupported) {
        if (stats) *stats = st;
        return false;
    }

    // declarations the rewrite needs, added before the first function
    uint32_t bound = in[3];
    std::vector<uint32_t> decls, decos;
    auto need_uint = [&] {
        if (!t_uint) t_uint = bound++, decls.insert(decls.end(), {(4u << 16) | OpTypeInt, t_uint, 32u, 0u});
        return t_uint;
    };
    auto need_bool = [&] {
        if (!t_bool) t_bool = bound++, decls.insert(decls.end(), {(2u << 16) | OpTypeBool, t_bool});
        return t_bool;
    };
    auto need_float = [&] {
        if (!t_float) t_float = bound++, decls.insert(decls.end(), {(3u << 16) | OpTypeFloat, t_float, 32u});
        return t_float;
    };
    auto uc = [&](uint32_t v) {
        auto it = uconst.find(v);
        if (it != uconst.end()) return it->second;
        const uint32_t t = need_uint(), id = bound++;
        decls.insert(decls.end(), {(4u << 16) | OpConstant, t, id, v});
        return uconst[v] = id;
    };
    auto zero = [&] {
        auto it = fconst.find(0);
        if (it != fconst.end()) return it->second;
        const uint32_t t = need_float(), id = bound++;
        decls.insert(decls.end(), {(4u << 16) | OpConstant, t, id, 0u});
        return fconst[0] = id;
    };
    bool new_frag_coord = false;
    auto need_frag_coord = [&] {
        if (!frag_coord) {
            if (!t_v4) t_v4 = bound++, decls.insert(decls.end(), {(4u << 16) | OpTypeVector, t_v4, need_float(), 4u});
            if (!p_in_v4) p_in_v4 = bound++, decls.insert(decls.end(), {(4u << 16) | OpTypePointer, p_in_v4, StorageInput, t_v4});
            frag_coord = bound++, new_frag_coord = true;
            decls.insert(decls.end(), {(4u << 16) | OpVariable, p_in_v4, frag_coord, StorageInput});
            decos.insert(decos.end(), {(4u << 16) | OpDecorate, frag_coord, DecorationBuiltIn, BuiltInFragCoord});
        }
        return frag_coord;
    };

    std::vector<uint32_t> body;
    auto emit = [&](std::initializer_list<uint32_t> words) { body.insert(body.end(), words); };
    // the pixel's column (axis 0) or row (axis 1) within its quad: 0 or 1
    auto quad_bit = [&](uint32_t axis) {
        const uint32_t fc = bound++, f = bound++, u = bound++, bit = bound++;
        emit({(4u << 16) | OpLoad, t_v4, fc, need_frag_coord()});
        emit({(5u << 16) | OpCompositeExtract, t_float, f, fc, axis});
        emit({(4u << 16) | OpConvertFToU, need_uint(), u, f});
        emit({(5u << 16) | OpBitwiseAnd, t_uint, bit, u, uc(1)});
        return bit;
    };
    // (x & 1) | (y & 1) << 1 as `res`
    auto quad_lane = [&](uint32_t x, uint32_t y, uint32_t res) {
        const uint32_t hi = bound++;
        emit({(5u << 16) | OpShiftLeftLogical, t_uint, hi, y, uc(1)});
        emit({(5u << 16) | OpBitwiseOr, t_uint, res, x, hi});
    };
    // `value` of the other pixel along one axis of the quad; `first` holds on the left (upper) pixel
    auto neighbour = [&](uint32_t value, uint32_t first, uint32_t derivative) {
        const uint32_t neg = bound++, a = bound++, da = bound++, b = bound++, db = bound++, res = bound++;
        emit({(4u << 16) | OpFNegate, t_float, neg, value});
        emit({(6u << 16) | OpSelect, t_float, a, first, neg, zero()});
        emit({(4u << 16) | derivative, t_float, da, a});          // 0 - -(the first pixel's value)
        emit({(6u << 16) | OpSelect, t_float, b, first, zero(), value});
        emit({(4u << 16) | derivative, t_float, db, b});          // the second pixel's value - 0
        emit({(6u << 16) | OpSelect, t_float, res, first, db, da});
        return res;
    };

    for (const Inst& n : insts) {
        if (n.at < first_function) continue;
        const uint32_t* w = &in[n.at];
        if (n.op == OpLoad && w[3] == lane && lane) {
            const uint32_t x = quad_bit(0), y = quad_bit(1);
            quad_lane(x, y, w[2]);
            st.lane_loads++;
        } else if (n.op == OpGroupNonUniformShuffle) {
            // d = source ^ lane: 1 the pixel beside, 2 the one below or above, 3 the diagonal; anything else is not in the quad
            const uint32_t res = w[2], value = w[4], src = w[5];
            const uint32_t x = quad_bit(0), y = quad_bit(1), me = bound++, d = bound++, left = bound++, top = bound++;
            quad_lane(x, y, me);
            emit({(5u << 16) | OpBitwiseXor, t_uint, d, src, me});
            emit({(5u << 16) | OpIEqual, need_bool(), left, x, uc(0)});
            emit({(5u << 16) | OpIEqual, t_bool, top, y, uc(0)});
            const uint32_t beside = neighbour(value, left, OpDPdxFine), below = neighbour(value, top, OpDPdyFine);
            const uint32_t across = neighbour(beside, top, OpDPdyFine);
            uint32_t acc = value;
            for (uint32_t dir = 3; dir >= 1; dir--) {
                const uint32_t eq = bound++, sel = dir == 1 ? res : bound++;
                emit({(5u << 16) | OpIEqual, t_bool, eq, d, uc(dir)});
                emit({(6u << 16) | OpSelect, t_float, sel, eq, dir == 3 ? across : dir == 2 ? below : beside, acc});
                acc = sel;
            }
            st.shuffles++;
        } else if (n.op == OpGroupNonUniformAll || n.op == OpGroupNonUniformAny) {
            emit({(4u << 16) | OpCopyObject, w[1], w[2], w[4]});
            st.votes++;
        } else {
            body.insert(body.end(), w, w + n.len);
        }
    }

    out.clear();
    out.reserve(first_function + body.size() + decls.size() + decos.size() + 2);
    out.insert(out.end(), in.begin(), in.begin() + 5);
    if (st.shuffles && !has_fine) out.insert(out.end(), {(2u << 16) | OpCapability, CapabilityDerivativeControl});
    for (const Inst& n : insts) {
        if (n.at >= first_function) break;
        const uint32_t* w = &in[n.at];
        // no subgroup operation is left: their capabilities go, and the lane variable with its name and decoration
        if (n.op == OpCapability && w[1] >= CapabilityGroupNonUniform && w[1] <= CapabilityGroupNonUniformQuad) continue;
        if (lane && (((n.op == OpName || n.op == OpDecorate) && w[1] == lane) || (n.op == OpVariable && w[2] == lane))) continue;
        if (n.at == first_type) out.insert(out.end(), decos.begin(), decos.end());
        if (n.at == entry_at) {
            // the interface list (the tail of OpEntryPoint) loses the lane and gets a FragCoord made here
            const size_t head = out.size();
            const uint32_t ids = interface_begin(w, n.len);
            out.insert(out.end(), w, w + (ids < n.len ? ids : n.len));
            for (uint32_t k = ids; k < n.len; k++)
                if (w[k] != lane || !lane) out.push_back(w[k]);
            if (new_frag_coord) out.push_back(frag_coord);
            out[head] = (static_cast<uint32_t>(out.size() - head) << 16) | OpEntryPoint;
            continue;
        }
        out.insert(out.end(), w, w + n.len);
    }
    out.insert(out.end(), decls.begin(), decls.end());
    out.insert(out.end(), body.begin(), body.end());
    out[3] = bound;
    if (stats) *stats = st;
    return true;
}

}  // namespace nxrt::nvn::be::gpu
