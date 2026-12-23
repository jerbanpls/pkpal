// SPDX-License-Identifier: GPL-3.0-or-later
// SPIR-V rewrites (declarations in nvn_spirv_patch.h).
#include "nvn_spirv_graph.h"
#include "nvn_spirv_patch.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <map>
#include <unordered_map>

namespace nxrt::nvn::be::gpu {
namespace {

enum : uint32_t {
    OpEntryPoint = 15, OpTypeVoid = 19, OpTypeInt = 21, OpTypeFloat = 22, OpTypeVector = 23, OpTypePointer = 32, OpTypeForwardPointer = 39,
    OpFunction = 54, OpVariable = 59, OpDecorate = 71,
    DecorationLocation = 30, StorageOutput = 3,
};

using spv::Inst;

bool is_type_or_constant(uint32_t op) { return (op >= OpTypeVoid && op <= OpTypeForwardPointer) || (op >= 41 && op <= 52); }

// What a pass that adds outputs has to know of a module, gathered one instruction at a time. Of equal types the last one counts; one too
// short for the operands read here does not. Word indices are 0 while there is none: the header is there.
struct Declarations {
    using TypeKey = std::pair<uint32_t, uint32_t>;
    size_t entry = 0, first_type = 0, first_function = 0;    // word indices; entry: the first OpEntryPoint
    std::array<uint32_t, 3> scalars{};                       // by SpvScalar: the 32-bit type, 0: none
    std::map<TypeKey, uint32_t> vectors;                     // (component type, count) -> vector type
    std::map<TypeKey, uint32_t> pointers;                    // (storage class, pointee) -> pointer type
    std::map<uint32_t, uint32_t> location;                   // id -> its Location
    std::map<uint32_t, uint32_t> outputs;                    // Output variable -> its pointer type

    uint32_t& scalar(SpvScalar s) { return scalars[static_cast<size_t>(s)]; }

    void add(const Inst& n, const uint32_t* w) {
        if (!first_type && is_type_or_constant(n.op)) first_type = n.at;
        if (!first_function && n.op == OpFunction) first_function = n.at;
        if (n.len < 3) return;
        if (n.op == OpEntryPoint && !entry) entry = n.at;
        if (n.op == OpTypeFloat && w[2] == 32) scalar(SpvScalar::Float) = w[1];
        if (n.len < 4) return;
        const bool whole_type = n.len == 4;      // these three types have no more words
        switch (n.op) {
            case OpTypeInt:
                if (whole_type && w[2] == 32 && w[3] <= 1) scalar(w[3] ? SpvScalar::Sint : SpvScalar::Uint) = w[1];
                break;
            case OpTypeVector:
                if (whole_type) vectors[{w[2], w[3]}] = w[1];
                break;
            case OpTypePointer:
                if (whole_type) pointers[{w[2], w[3]}] = w[1];
                break;
            case OpDecorate:
                if (w[2] == DecorationLocation) location[w[1]] = w[3];
                break;
            case OpVariable:
                if (w[3] == StorageOutput) outputs[w[2]] = w[1];
                break;
            default: break;
        }
    }
};

struct Insertion {
    size_t at;                  // word index in the module it goes in front of
    const spv::Words* words;
};

}  // namespace

bool spirv_add_outputs(const std::vector<uint32_t>& in, const std::vector<SpvOutputSlot>& slots, std::vector<uint32_t>& out) {
    if (slots.empty()) return false;
    std::vector<Inst> insts;
    if (!spv::decode(in, insts)) return false;
    Declarations have;
    for (const Inst& n : insts) have.add(n, &in[n.at]);
    if (!have.entry || !have.first_type || !have.first_function || !have.scalar(SpvScalar::Float)) return false;
    for (const auto& [variable, type] : have.outputs) {
        const auto taken = have.location.find(variable);
        if (taken == have.location.end()) continue;
        for (const SpvOutputSlot& slot : slots)
            if (slot.location == taken->second) return false;
    }

    // The new ids and their order are part of the key of the player's stored pipelines: do not reorder.
    uint32_t bound = in[3];
    spv::Words decorations, declarations, interface_ids;
    const auto declare_vec4_pointer = [&](SpvScalar kind) {
        uint32_t& scalar = have.scalar(kind);
        if (!scalar) {                           // an integer: a module without the float was refused
            scalar = bound++;
            declarations.insert(declarations.end(), {spv::head(OpTypeInt, 4), scalar, 32u, kind == SpvScalar::Sint ? 1u : 0u});
        }
        const auto [vector, new_vector] = have.vectors.try_emplace({scalar, 4u}, bound);
        if (new_vector) declarations.insert(declarations.end(), {spv::head(OpTypeVector, 4), bound++, scalar, 4u});
        const auto [pointer, new_pointer] = have.pointers.try_emplace({StorageOutput, vector->second}, bound);
        if (new_pointer) declarations.insert(declarations.end(), {spv::head(OpTypePointer, 4), bound++, StorageOutput, vector->second});
        return pointer->second;
    };
    for (const SpvOutputSlot& slot : slots) {
        const uint32_t pointer = declare_vec4_pointer(slot.type), variable = bound++;
        declarations.insert(declarations.end(), {spv::head(OpVariable, 4), pointer, variable, StorageOutput});
        decorations.insert(decorations.end(), {spv::head(OpDecorate, 4), variable, DecorationLocation, slot.location});
        interface_ids.push_back(variable);
    }

    // The interface comes first: where two places are the same, its ids still belong to the instruction before.
    const size_t entry_len = in[have.entry] >> 16;
    std::array<Insertion, 3> insertions{{{have.entry + entry_len, &interface_ids},
                                         {have.first_type, &decorations},
                                         {have.first_function, &declarations}}};
    std::stable_sort(insertions.begin(), insertions.end(), [](const Insertion& a, const Insertion& b) { return a.at < b.at; });
    spv::Words result;
    result.reserve(in.size() + interface_ids.size() + decorations.size() + declarations.size());
    auto copied = in.begin();
    for (const Insertion& insertion : insertions) {
        const auto place = in.begin() + static_cast<std::ptrdiff_t>(insertion.at);
        result.insert(result.end(), copied, place);
        if (insertion.words == &interface_ids) result[result.size() - entry_len] += static_cast<uint32_t>(interface_ids.size()) << 16;
        result.insert(result.end(), insertion.words->begin(), insertion.words->end());
        copied = place;
    }
    result.insert(result.end(), copied, in.end());
    result[3] = bound;
    out = std::move(result);
    return true;
}

}  // namespace nxrt::nvn::be::gpu

namespace nxrt::nvn::be::gpu {

bool spirv_dual_source_output(const std::vector<uint32_t>& in, std::vector<uint32_t>& out) {
    std::vector<Inst> insts;
    if (!spv::decode(in, insts)) return false;
    std::map<uint32_t, bool> is_output;
    for (const Inst& n : insts)
        if (n.op == OpVariable && n.len >= 4 && in[n.at + 3] == StorageOutput) is_output[in[n.at + 2]] = true;
    std::vector<uint32_t> result;
    result.reserve(in.size() + 4);
    result.insert(result.end(), in.begin(), in.begin() + 5);
    bool changed = false;
    for (const Inst& n : insts) {
        const uint32_t* w = &in[n.at];
        if (n.op == OpDecorate && n.len == 4 && w[2] == DecorationLocation && w[3] == 1 && is_output.count(w[1])) {
            result.insert(result.end(), {(4u << 16) | OpDecorate, w[1], DecorationLocation, 0u});
            result.insert(result.end(), {(4u << 16) | OpDecorate, w[1], 32u /* Index */, 1u});
            changed = true;
            continue;
        }
        result.insert(result.end(), in.begin() + static_cast<std::ptrdiff_t>(n.at), in.begin() + static_cast<std::ptrdiff_t>(n.at + n.len));
    }
    if (!changed) return false;
    out = std::move(result);
    return true;
}

}  // namespace nxrt::nvn::be::gpu

namespace nxrt::nvn::be::gpu {
namespace {
enum : uint32_t { OpCapability = 17, OpExecutionMode = 16, OpConstant = 43, OpStore = 62, OpLoad = 61, OpCopyObject = 83, OpAccessChain = 65, OpInBoundsAccessChain = 66,
                  DecOffset = 35, DecXfbBuffer = 36, DecXfbStride = 37, CapTransformFeedback = 53, ExecXfb = 11 };
}  // namespace

bool spirv_add_xfb(const std::vector<uint32_t>& in, std::vector<uint32_t>& out, std::vector<SpvXfbOutput>* layout, uint32_t* stride) {
    std::vector<Inst> insts;
    if (!spv::decode(in, insts)) return false;
    uint32_t bound = in[3];
    Declarations have;
    size_t first_cap_end = 0, after_entry = 0;                        // behind the last OpCapability; behind the last OpEntryPoint / OpExecutionMode
    std::unordered_map<uint32_t, uint32_t> constants;                 // OpConstant -> its value (the low word)
    std::map<uint32_t, uint32_t> max_component;                       // variable -> highest constant component index stored (+1)
    std::map<uint32_t, bool> whole;                                   // variable used as a whole (store, load, copy)
    for (const Inst& n : insts) {
        const uint32_t* w = &in[n.at];
        have.add(n, w);
        if (n.op == OpCapability) first_cap_end = n.at + n.len;
        else if (n.op == OpEntryPoint || n.op == OpExecutionMode) after_entry = n.at + n.len;
        else if (n.op == OpConstant && n.len >= 4) constants[w[2]] = w[3];
    }
    const uint32_t f32 = have.scalar(SpvScalar::Float), entry_id = have.entry ? in[have.entry + 2] : 0;
    if (!have.first_type || !first_cap_end || !after_entry || !f32 || !entry_id) return false;
    auto is_captured = [&](uint32_t v) { return have.location.count(v) && have.outputs.count(v); };
    for (const Inst& n : insts) {
        const uint32_t* w = &in[n.at];
        if ((n.op == OpAccessChain || n.op == OpInBoundsAccessChain) && n.len >= 5) {
            const uint32_t base = w[3];
            if (!is_captured(base)) continue;
            auto c = constants.find(w[4]);
            if (c == constants.end()) whole[base] = true;
            else max_component[base] = std::max(max_component[base], c->second + 1);
        } else if (n.op == OpStore && n.len >= 3) {
            if (is_captured(w[1])) whole[w[1]] = true;
        } else if ((n.op == OpLoad || n.op == OpCopyObject) && n.len >= 4) {
            if (is_captured(w[3])) whole[w[3]] = true;
        }
    }
    // the captured variables in Location order, each narrowed to the components that are stored
    std::map<uint32_t, uint32_t> by_location;   // Location -> variable id
    for (const auto& kv : have.outputs)
        if (have.location.count(kv.first)) by_location[have.location[kv.first]] = kv.first;
    if (by_location.empty()) return false;
    std::vector<uint32_t> decos, decls;
    std::map<uint32_t, uint32_t> new_ptr;       // variable id -> replacement pointer type
    uint32_t offset = 0;
    std::vector<SpvXfbOutput> lay;
    std::vector<std::pair<uint32_t, uint32_t>> decorate;   // variable, byte offset
    for (const auto& kv : by_location) {
        const uint32_t var = kv.second;
        uint32_t ncomp = (whole.count(var) || !max_component.count(var)) ? 4u : std::min(4u, max_component[var]);
        if (ncomp < 2) ncomp = 4;                // a lone scalar component keeps its vec4 (a scalar cannot be indexed)
        if (ncomp != 4) {
            const std::pair<uint32_t, uint32_t> vk = {f32, ncomp};
            uint32_t vid;
            auto vit = have.vectors.find(vk);
            if (vit != have.vectors.end()) {
                vid = vit->second;
            } else {
                vid = bound++;
                decls.insert(decls.end(), {(4u << 16) | OpTypeVector, vid, f32, ncomp});
                have.vectors[vk] = vid;
            }
            const std::pair<uint32_t, uint32_t> pk = {StorageOutput, vid};
            uint32_t pid;
            auto pit = have.pointers.find(pk);
            if (pit != have.pointers.end()) {
                pid = pit->second;
            } else {
                pid = bound++;
                decls.insert(decls.end(), {(4u << 16) | OpTypePointer, pid, StorageOutput, vid});
                have.pointers[pk] = pid;
            }
            new_ptr[var] = pid;
        }
        decorate.push_back({var, offset});
        lay.push_back({kv.first, ncomp, offset});
        offset += 4 * ncomp;
    }
    for (const auto& d : decorate) {
        decos.insert(decos.end(), {(4u << 16) | OpDecorate, d.first, DecXfbBuffer, 0u});
        decos.insert(decos.end(), {(4u << 16) | OpDecorate, d.first, DecXfbStride, offset});
        decos.insert(decos.end(), {(4u << 16) | OpDecorate, d.first, DecOffset, d.second});
    }
    std::vector<uint32_t> res;
    res.reserve(in.size() + decos.size() + decls.size() + 8);
    res.insert(res.end(), in.begin(), in.begin() + 5);
    res[3] = bound;
    bool decls_done = false;
    for (const Inst& n : insts) {
        if (n.at == have.first_type) res.insert(res.end(), decos.begin(), decos.end());
        // the new vector and pointer types go in front of the first variable that uses one (every type precedes its users)
        if (!decls_done && ((n.op == OpVariable && n.len >= 4 && in[n.at + 3] == StorageOutput && new_ptr.count(in[n.at + 2])) || n.op == OpFunction)) {
            res.insert(res.end(), decls.begin(), decls.end());
            decls_done = true;
        }
        std::vector<uint32_t> copy(in.begin() + static_cast<std::ptrdiff_t>(n.at), in.begin() + static_cast<std::ptrdiff_t>(n.at + n.len));
        if (n.op == OpVariable && copy.size() >= 4 && copy[3] == StorageOutput) {
            auto it = new_ptr.find(copy[2]);
            if (it != new_ptr.end()) copy[1] = it->second;
        }
        res.insert(res.end(), copy.begin(), copy.end());
        if (n.at + n.len == first_cap_end) res.insert(res.end(), {(2u << 16) | OpCapability, CapTransformFeedback});
        if (n.at + n.len == after_entry) res.insert(res.end(), {(3u << 16) | OpExecutionMode, entry_id, ExecXfb});
    }
    if (!decls_done) return false;
    out = std::move(res);
    if (layout) *layout = lay;
    if (stride) *stride = offset;
    return true;
}

bool spirv_outputs_to_private(const std::vector<uint32_t>& in, std::vector<uint32_t>& out) {
    if (in.size() < 5) return false;
    enum : uint32_t { OpVariableOp = 59, OpDecorateOp = 71, OpEntryPointOp = 15, StoragePrivate = 6, DecIndex = 32, DecComponent = 31, DecBuiltIn = 11 };
    std::vector<Inst> insts;
    if (!spv::decode(in, insts)) return false;
    std::map<uint32_t, bool> out_var, has_location, builtin;
    for (const Inst& n : insts) {
        const uint32_t* w = &in[n.at];
        if (n.op == OpVariableOp && n.len >= 4 && w[3] == StorageOutput) out_var[w[2]] = true;
        else if (n.op == OpDecorateOp && n.len >= 4 && w[2] == DecorationLocation) has_location[w[1]] = true;
        else if (n.op == OpDecorateOp && n.len >= 4 && w[2] == DecBuiltIn) builtin[w[1]] = true;
    }
    if (out_var.empty()) return false;
    for (const auto& kv : out_var)
        if (builtin.count(kv.first) || !has_location.count(kv.first)) return false;
    const bool before_14 = in[1] < 0x10400;
    std::vector<uint32_t> res(in.begin(), in.begin() + 5);
    res.reserve(in.size());
    for (const Inst& n : insts) {
        std::vector<uint32_t> c(in.begin() + static_cast<std::ptrdiff_t>(n.at), in.begin() + static_cast<std::ptrdiff_t>(n.at + n.len));
        if (n.op == OpTypePointer && n.len == 4 && c[2] == StorageOutput) c[2] = StoragePrivate;
        else if (n.op == OpVariableOp && n.len >= 4 && c[3] == StorageOutput) c[3] = StoragePrivate;
        else if (n.op == OpDecorateOp && n.len >= 4 && out_var.count(c[1]) && (c[2] == DecorationLocation || c[2] == DecIndex || c[2] == DecComponent)) continue;
        else if (n.op == OpEntryPointOp && before_14) {
            // OpEntryPoint model id name... interface ids: drop the output variables from the interface
            size_t name_words = 0;
            const char* nm = reinterpret_cast<const char*>(&c[3]);
            const size_t max_chars = (c.size() - 3) * 4;
            size_t chars = 0;
            while (chars < max_chars && nm[chars]) ++chars;
            name_words = chars / 4 + 1;
            const size_t iface = 3 + name_words;
            std::vector<uint32_t> d(c.begin(), c.begin() + static_cast<std::ptrdiff_t>(std::min(iface, c.size())));
            for (size_t i = iface; i < c.size(); ++i)
                if (!out_var.count(c[i])) d.push_back(c[i]);
            d[0] = (static_cast<uint32_t>(d.size()) << 16) | OpEntryPointOp;
            c = d;
        }
        res.insert(res.end(), c.begin(), c.end());
    }
    out = std::move(res);
    return true;
}

}  // namespace nxrt::nvn::be::gpu

namespace nxrt::nvn::be::gpu {

bool spirv_gs_passthrough(const std::vector<uint32_t>& in, const std::vector<SpvOutputSlot>& slots, std::vector<uint32_t>& out) {
    enum : uint32_t { OpExecutionModeOp = 16, OpConstantOp = 43, OpLoadOp = 61, OpStoreOp = 62, OpAccessChainOp = 65, OpEmitVertexOp = 218,
                      OpTypeArrayOp = 28, StorageInput = 1, ExecInputTriangles = 22 };
    for (const SpvOutputSlot& s : slots)
        if (s.type != SpvScalar::Float) return false;
    std::vector<uint32_t> tmp;
    if (!spirv_add_outputs(in, slots, tmp)) return false;       // the outputs (never written yet) and the interface entries

    std::vector<Inst> insts;
    if (!spv::decode(tmp, insts)) return false;
    uint32_t bound = tmp[3];
    uint32_t f32 = 0, int32 = 0, v4 = 0, ptr_in_v4 = 0, first_function = 0, input_triangles = 0;
    std::map<uint32_t, uint32_t> location, var_type, array_elem, array_len_id, int_const;   // var -> Location / pointer type; array type -> element / length id; value -> id
    std::map<uint32_t, uint32_t> ptr_pointee, const_value;
    std::map<uint32_t, uint32_t> input_var, output_var;                                     // Location -> variable id
    for (const Inst& n : insts) {
        const uint32_t* w = &tmp[n.at];
        if (!first_function && n.op == OpFunction) first_function = static_cast<uint32_t>(n.at);
        if (n.op == OpExecutionModeOp && n.len >= 3 && w[2] == ExecInputTriangles) input_triangles = 1;
        if (n.op == OpTypeFloat && n.len >= 3 && w[2] == 32) f32 = w[1];
        else if (n.op == OpTypeInt && n.len == 4 && w[2] == 32 && w[3] == 1) int32 = w[1];
        else if (n.op == OpTypeVector && n.len == 4 && w[3] == 4 && f32 && w[2] == f32) v4 = w[1];
        else if (n.op == OpTypePointer && n.len == 4) { ptr_pointee[w[1]] = w[3]; if (w[2] == StorageInput && w[3] == v4) ptr_in_v4 = w[1]; }
        else if (n.op == OpTypeArrayOp && n.len == 4) { array_elem[w[1]] = w[2]; array_len_id[w[1]] = w[3]; }
        else if (n.op == OpConstantOp && n.len == 4) { const_value[w[2]] = w[3]; if (w[1] == int32) int_const[w[3]] = w[2]; }
        else if (n.op == OpDecorate && n.len >= 4 && w[2] == DecorationLocation) location[w[1]] = w[3];
        else if (n.op == OpVariable && n.len >= 4) var_type[w[2]] = w[1];
    }
    if (!input_triangles || !f32 || !v4 || !int32 || !first_function) return false;
    for (const Inst& n : insts) {
        const uint32_t* w = &tmp[n.at];
        if (n.op != OpVariable || n.len < 4 || !location.count(w[2])) continue;
        (w[3] == StorageInput ? input_var : output_var)[location[w[2]]] = w[2];
    }
    // every slot: an Input array [3] of vec4 and the Output variable spirv_add_outputs made
    std::vector<std::pair<uint32_t, uint32_t>> copies;   // (input var, output var)
    for (const SpvOutputSlot& s : slots) {
        if (!input_var.count(s.location) || !output_var.count(s.location)) return false;
        const uint32_t ptr = var_type[input_var[s.location]];
        const uint32_t arr = ptr_pointee.count(ptr) ? ptr_pointee[ptr] : 0;
        if (!arr || !array_elem.count(arr) || array_elem[arr] != v4 || !const_value.count(array_len_id[arr]) || const_value[array_len_id[arr]] != 3) return false;
        copies.emplace_back(input_var[s.location], output_var[s.location]);
    }
    uint32_t emits = 0;
    for (const Inst& n : insts) emits += n.op == OpEmitVertexOp;
    if (emits != 3) return false;

    std::vector<uint32_t> decls;
    if (!ptr_in_v4) { ptr_in_v4 = bound++; decls.insert(decls.end(), {(4u << 16) | OpTypePointer, ptr_in_v4, StorageInput, v4}); }
    for (uint32_t k = 0; k < 3; ++k)
        if (!int_const.count(k)) { const uint32_t id = bound++; int_const[k] = id; decls.insert(decls.end(), {(4u << 16) | OpConstantOp, int32, id, k}); }

    out.clear();
    out.reserve(tmp.size() + decls.size() + 12 * copies.size() + 8);
    out.insert(out.end(), tmp.begin(), tmp.begin() + 5);
    uint32_t emit_index = 0;
    for (const Inst& n : insts) {
        if (n.at == first_function) out.insert(out.end(), decls.begin(), decls.end());
        if (n.op == OpEmitVertexOp) {
            for (const auto& c : copies) {
                const uint32_t chain = bound++, val = bound++;
                out.insert(out.end(), {(5u << 16) | OpAccessChainOp, ptr_in_v4, chain, c.first, int_const[emit_index]});
                out.insert(out.end(), {(4u << 16) | OpLoadOp, v4, val, chain});
                out.insert(out.end(), {(3u << 16) | OpStoreOp, c.second, val});
            }
            ++emit_index;
        }
        out.insert(out.end(), tmp.begin() + static_cast<std::ptrdiff_t>(n.at), tmp.begin() + static_cast<std::ptrdiff_t>(n.at + n.len));
    }
    out[3] = bound;
    return true;
}

}  // namespace nxrt::nvn::be::gpu

namespace nxrt::nvn::be::gpu {

bool spirv_int_attributes(const std::vector<uint32_t>& in, const std::vector<SpvIntSlot>& slots, std::vector<uint32_t>& out) {
    enum : uint32_t { OpTypeIntOp = 21, OpTypeFloatOp = 22, OpTypeVectorOp = 23, OpTypeArrayOp = 28, OpTypePointerOp = 32, OpConstantOp = 43, OpVariableOp = 59,
                      OpLoadOp = 61, OpStoreOp = 62, OpAccessChainOp = 65, OpInBoundsAccessChainOp = 66, OpDecorateOp = 71, OpCompositeConstructOp = 80,
                      OpBitcastOp = 124, OpEntryPointOp = 15, OpFunctionOp = 54, DecComponent = 31, StorageInputC = 1, StoragePrivateC = 6 };
    if (slots.empty()) return false;
    std::vector<Inst> insts;
    if (!spv::decode(in, insts)) return false;
    uint32_t bound = in[3];
    uint32_t f32 = 0, v4 = 0, u32 = 0, s32 = 0, entry_id = 0;
    std::map<std::pair<uint32_t, uint32_t>, uint32_t> ptrs;      // (storage, pointee) -> pointer type id
    std::map<uint32_t, uint32_t> ptr_pointee, location, var_type;
    std::map<uint32_t, size_t> type_at;
    std::map<uint32_t, uint32_t> vec4_of;                         // scalar type id -> its vec4 id
    std::map<uint32_t, uint32_t> array_elem, array_len_id, const_value;   // array type -> element type / length constant; constant -> value
    for (const Inst& n : insts) {
        const uint32_t* w = &in[n.at];
        if (n.op == OpTypeFloatOp && n.len >= 3 && w[2] == 32) { f32 = w[1]; type_at[w[1]] = n.at; }
        else if (n.op == OpTypeIntOp && n.len == 4 && w[2] == 32) { (w[3] ? s32 : u32) = w[1]; type_at[w[1]] = n.at; }
        else if (n.op == OpTypeVectorOp && n.len == 4 && w[3] == 4) { vec4_of[w[2]] = w[1]; type_at[w[1]] = n.at; }
        else if (n.op == OpTypeArrayOp && n.len == 4) { array_elem[w[1]] = w[2]; array_len_id[w[1]] = w[3]; type_at[w[1]] = n.at; }
        else if (n.op == OpConstantOp && n.len == 4) const_value[w[2]] = w[3];
        else if (n.op == OpTypePointerOp && n.len == 4) { ptrs[{w[2], w[3]}] = w[1]; ptr_pointee[w[1]] = w[3]; type_at[w[1]] = n.at; }
        else if (n.op == OpDecorateOp && n.len >= 4 && w[2] == DecorationLocation) location[w[1]] = w[3];
        else if (n.op == OpVariableOp && n.len >= 4) var_type[w[2]] = w[1];
        else if (n.op == OpEntryPointOp && !entry_id) entry_id = w[2];
    }
    if (!f32 || !vec4_of.count(f32) || !entry_id) return false;
    v4 = vec4_of[f32];
    // One piece of work per input variable that changes. A plain variable is one vec4 at its Location; the translator also declares an Input
    // array of vec4 (a shader that indexes its attributes with a computed index), which covers Locations base .. base + length - 1.
    struct Elem { uint32_t location; int kind; uint32_t new_var; };   // kind 0 float, 1 uint, 2 sint
    struct Work { uint32_t old_var, old_ptr, array_type; size_t var_at; std::vector<Elem> elems; };
    std::vector<Work> work;
    size_t first_var_at = SIZE_MAX;
    std::map<uint32_t, int> slot_kind;                            // Location -> 1 uint / 2 sint
    for (const SpvIntSlot& sl : slots) slot_kind[sl.location] = sl.is_signed ? 2 : 1;
    std::map<uint32_t, size_t> work_of_var;
    for (const SpvIntSlot& sl : slots) {
        uint32_t var = 0;
        size_t at = 0;
        uint32_t array_type = 0, base = 0, len = 0;
        for (const Inst& n : insts) {
            const uint32_t* w = &in[n.at];
            if (n.op != OpVariableOp || n.len < 4 || w[3] != StorageInputC || !location.count(w[2])) continue;
            const uint32_t loc = location[w[2]], ptr = w[1];
            if (loc == sl.location && ptr_pointee.count(ptr) && ptr_pointee[ptr] == v4) { var = w[2]; at = n.at; array_type = 0; }
            else if (ptr_pointee.count(ptr) && array_elem.count(ptr_pointee[ptr]) && array_elem[ptr_pointee[ptr]] == v4 &&
                     const_value.count(array_len_id[ptr_pointee[ptr]])) {
                const uint32_t n_elems = const_value[array_len_id[ptr_pointee[ptr]]];
                if (sl.location >= loc && sl.location < loc + n_elems) { var = w[2]; at = n.at; array_type = ptr_pointee[ptr]; base = loc; len = n_elems; }
            }
        }
        if (!var) return false;
        if (work_of_var.count(var)) continue;                      // the array of an earlier slot
        Work wk{var, var_type[var], array_type, at, {}};
        if (array_type) {
            for (uint32_t e = 0; e < len; ++e) wk.elems.push_back({base + e, slot_kind.count(base + e) ? slot_kind[base + e] : 0, 0});
        } else {
            wk.elems.push_back({sl.location, sl.is_signed ? 2 : 1, 0});
        }
        work_of_var[var] = work.size();
        work.push_back(std::move(wk));
        first_var_at = std::min(first_var_at, at);
    }
    // the types the new variables need have to be declared before the first variable that changes
    std::vector<uint32_t> types;
    auto need_scalar = [&](bool is_signed) -> uint32_t {
        const uint32_t t = is_signed ? s32 : u32;
        return t && type_at.count(t) && type_at[t] < first_var_at ? t : 0;
    };
    auto vec4_for = [&](uint32_t scalar) -> uint32_t {
        auto it = vec4_of.find(scalar);
        if (it != vec4_of.end() && type_at[it->second] < first_var_at) return it->second;
        const uint32_t id = bound++;
        types.insert(types.end(), {(4u << 16) | OpTypeVectorOp, id, scalar, 4u});
        vec4_of[scalar] = id;
        type_at[id] = 0;
        return id;
    };
    auto ptr_for = [&](uint32_t storage, uint32_t pointee) -> uint32_t {
        auto it = ptrs.find({storage, pointee});
        if (it != ptrs.end() && type_at[it->second] < first_var_at) return it->second;
        const uint32_t id = bound++;
        types.insert(types.end(), {(4u << 16) | OpTypePointerOp, id, storage, pointee});
        ptrs[{storage, pointee}] = id;
        ptr_pointee[id] = pointee;
        type_at[id] = 0;
        return id;
    };
    std::map<uint32_t, uint32_t> priv_ptr_of;    // old Input pointer type -> the Private pointer type to the same pointee
    auto private_of = [&](uint32_t old_ptr) -> uint32_t {
        auto it = priv_ptr_of.find(old_ptr);
        if (it != priv_ptr_of.end()) return it->second;
        return priv_ptr_of[old_ptr] = ptr_for(StoragePrivateC, ptr_pointee[old_ptr]);
    };
    std::map<uint32_t, uint32_t> old_to_work;    // old var -> index in work
    std::vector<uint32_t> decls_after_types, decos;
    uint32_t v4u = 0, v4i = 0;
    for (size_t i = 0; i < work.size(); ++i) {
        Work& wk = work[i];
        for (Elem& el : wk.elems) {
            uint32_t vec = v4;
            if (el.kind) {
                const uint32_t sc = need_scalar(el.kind == 2);
                if (!sc) return false;
                uint32_t& vv = el.kind == 2 ? v4i : v4u;
                if (!vv) vv = vec4_for(sc);
                vec = vv;
            }
            const uint32_t in_ptr = ptr_for(StorageInputC, vec);
            el.new_var = bound++;
            decls_after_types.insert(decls_after_types.end(), {(4u << 16) | OpVariableOp, in_ptr, el.new_var, StorageInputC});
            decos.insert(decos.end(), {(4u << 16) | OpDecorateOp, el.new_var, DecorationLocation, el.location});
        }
        private_of(wk.old_ptr);
        old_to_work[wk.old_var] = static_cast<uint32_t>(i);
    }

    // the pointer types the access chains into the old inputs get (declared before the first changed variable)
    for (const Inst& n : insts) {
        const uint32_t* w = &in[n.at];
        if ((n.op == OpAccessChainOp || n.op == OpInBoundsAccessChainOp) && n.len >= 5 && old_to_work.count(w[3])) {
            if (!ptr_pointee.count(w[1])) return false;
            private_of(w[1]);
        }
    }

    // the entry function: the new instructions go behind its leading OpVariable run
    uint32_t entry_func = 0;
    for (const Inst& n : insts)
        if (n.op == OpEntryPointOp) { entry_func = in[n.at + 2]; break; }
    size_t insert_at = 0;
    for (size_t k = 0; k < insts.size() && !insert_at; ++k) {
        if (insts[k].op == OpFunctionOp && in[insts[k].at + 2] == entry_func) {
            size_t j = k + 1;
            while (j < insts.size() && insts[j].op != 248 /* OpLabel */) ++j;
            ++j;
            while (j < insts.size() && insts[j].op == OpVariableOp) ++j;
            if (j < insts.size()) insert_at = insts[j].at;
        }
    }
    if (!insert_at) return false;
    std::vector<uint32_t> init;
    for (const Work& wk : work) {
        std::vector<uint32_t> values;
        for (const Elem& el : wk.elems) {
            if (!el.kind) {                                        // a float element: the new input holds the same value
                const uint32_t loaded = bound++;
                init.insert(init.end(), {(4u << 16) | OpLoadOp, v4, loaded, el.new_var});
                values.push_back(loaded);
                continue;
            }
            const uint32_t vec = el.kind == 2 ? v4i : v4u;
            const uint32_t loaded = bound++, cast = bound++;
            init.insert(init.end(), {(4u << 16) | OpLoadOp, vec, loaded, el.new_var});
            init.insert(init.end(), {(4u << 16) | OpBitcastOp, v4, cast, loaded});
            values.push_back(cast);
        }
        if (!wk.array_type) {
            init.insert(init.end(), {(3u << 16) | OpStoreOp, wk.old_var, values[0]});
        } else {
            const uint32_t whole = bound++;
            init.push_back(((3u + static_cast<uint32_t>(values.size())) << 16) | OpCompositeConstructOp);
            init.push_back(wk.array_type);
            init.push_back(whole);
            init.insert(init.end(), values.begin(), values.end());
            init.insert(init.end(), {(3u << 16) | OpStoreOp, wk.old_var, whole});
        }
    }

    out.clear();
    out.reserve(in.size() + types.size() + decls_after_types.size() + decos.size() + init.size() + 16);
    out.insert(out.end(), in.begin(), in.begin() + 5);
    size_t first_function = 0;
    for (const Inst& n : insts)
        if (n.op == OpFunctionOp) { first_function = n.at; break; }
    bool deco_done = false;
    for (const Inst& n : insts) {
        const uint32_t* w = &in[n.at];
        if (!deco_done && is_type_or_constant(n.op)) { out.insert(out.end(), decos.begin(), decos.end()); deco_done = true; }
        if (n.at == first_var_at) out.insert(out.end(), types.begin(), types.end());
        if (n.at == first_function) out.insert(out.end(), decls_after_types.begin(), decls_after_types.end());
        if (n.at == insert_at) out.insert(out.end(), init.begin(), init.end());
        std::vector<uint32_t> c(in.begin() + static_cast<std::ptrdiff_t>(n.at), in.begin() + static_cast<std::ptrdiff_t>(n.at + n.len));
        if (n.op == OpVariableOp && n.len >= 4 && old_to_work.count(w[2])) {            // the old input becomes a private variable
            c[1] = private_of(work[old_to_work[w[2]]].old_ptr);
            c[3] = StoragePrivateC;
        } else if (n.op == OpDecorateOp && n.len >= 4 && old_to_work.count(w[1]) && (w[2] == DecorationLocation || w[2] == DecComponent)) {
            continue;
        } else if ((n.op == OpAccessChainOp || n.op == OpInBoundsAccessChainOp) && n.len >= 5 && old_to_work.count(w[3])) {
            c[1] = private_of(w[1]);                                                       // a pointer into the old input is a Private pointer now
        } else if (n.op == OpEntryPointOp) {
            // OpEntryPoint model id name... interface ids: the name is a literal string. The old input leaves the interface and its new
            // inputs join it.
            const char* nm = reinterpret_cast<const char*>(&c[3]);
            size_t chars = 0;
            while (chars < (c.size() - 3) * 4 && nm[chars]) ++chars;
            const size_t iface = 3 + chars / 4 + 1;
            std::vector<uint32_t> nc(c.begin(), c.begin() + static_cast<std::ptrdiff_t>(iface));
            for (size_t k = iface; k < c.size(); ++k) {
                if (old_to_work.count(c[k])) {
                    for (const Elem& el : work[old_to_work[c[k]]].elems) nc.push_back(el.new_var);
                } else {
                    nc.push_back(c[k]);
                }
            }
            nc[0] = (static_cast<uint32_t>(nc.size()) << 16) | (nc[0] & 0xffff);
            c = std::move(nc);
        }
        out.insert(out.end(), c.begin(), c.end());
    }
    out[3] = bound;
    return true;
}


std::vector<SpvIntSlot> spirv_predict_int_inputs(const std::vector<uint32_t>& in) {
    enum : uint32_t { OpTypeIntOp = 21, OpTypeFloatOp = 22, OpTypeVectorOp = 23, OpTypeArrayOp = 28, OpTypePointerOp = 32, OpConstantOp = 43, OpVariableOp = 59,
                      OpLoadOp = 61, OpStoreOp = 62, OpAccessChainOp = 65, OpInBoundsAccessChainOp = 66, OpDecorateOp = 71, OpBitcastOp = 124, StorageInputC = 1 };
    std::vector<SpvIntSlot> result;
    if (in.size() < 5) return result;
    uint32_t f32 = 0, v4 = 0;
    std::map<uint32_t, bool> is_int32;                               // type id -> 32-bit integer
    std::map<uint32_t, uint32_t> ptr_pointee, array_elem, array_len, const_value, location, var_ptr;
    std::map<uint32_t, uint32_t> var_elems;                          // candidate Input variable -> number of vec4 elements (1 for a plain vec4)
    std::vector<Inst> insts;
    if (!spv::decode(in, insts)) return result;
    for (const Inst& n : insts) {
        const uint32_t* w = &in[n.at];
        if (n.op == OpTypeFloatOp && n.len >= 3 && w[2] == 32) f32 = w[1];
        else if (n.op == OpTypeIntOp && n.len == 4 && w[2] == 32) is_int32[w[1]] = true;
        else if (n.op == OpTypeVectorOp && n.len == 4 && w[3] == 4 && w[2] == f32 && f32) v4 = w[1];
        else if (n.op == OpTypeArrayOp && n.len == 4) { array_elem[w[1]] = w[2]; array_len[w[1]] = w[3]; }
        else if (n.op == OpConstantOp && n.len == 4) const_value[w[2]] = w[3];
        else if (n.op == OpTypePointerOp && n.len == 4 && w[2] == StorageInputC) ptr_pointee[w[1]] = w[3];
        else if (n.op == OpDecorateOp && n.len >= 4 && w[2] == DecorationLocation) location[w[1]] = w[3];
        else if (n.op == OpVariableOp && n.len >= 4 && w[3] == StorageInputC) var_ptr[w[2]] = w[1];
    }
    if (!f32 || !v4) return result;
    for (const auto& [var, ptr] : var_ptr) {
        if (!location.count(var) || !ptr_pointee.count(ptr)) continue;
        const uint32_t t = ptr_pointee[ptr];
        if (t == v4) var_elems[var] = 1;
        else if (array_elem.count(t) && array_elem[t] == v4 && const_value.count(array_len[t]) && const_value[array_len[t]] <= 16) var_elems[var] = const_value[array_len[t]];
    }
    if (var_elems.empty()) return result;
    // use counts per location: [0] bitcast to a 32-bit integer, [1] anything else
    std::map<uint32_t, std::pair<uint32_t, uint32_t>> uses;
    std::map<uint32_t, uint32_t> chain_loc;                          // access chain result -> location
    std::map<uint32_t, uint32_t> load_loc;                           // load result -> location
    std::map<uint32_t, uint32_t> pvar_loc;                           // local variable that holds a loaded attribute -> location
    auto spoil_var = [&](uint32_t var) { for (uint32_t e = 0; e < var_elems[var]; ++e) ++uses[location[var] + e].second; };
    for (const Inst& n : insts) {
        const uint32_t* w = &in[n.at];
        if ((n.op == OpAccessChainOp || n.op == OpInBoundsAccessChainOp) && n.len >= 5 && var_elems.count(w[3])) {
            const uint32_t var = w[3];
            const uint32_t indices = n.len - 4;
            const bool array = var_elems[var] > 1 || indices == 2;
            const uint32_t want = array ? 2 : 1;
            // a computed index reads whichever attribute the shader picks at run time: not counted either way
            if (indices != want || !const_value.count(w[4]) || (want == 2 && !const_value.count(w[5]))) continue;
            const uint32_t elem = array ? const_value[w[4]] : 0;
            if (elem >= var_elems[var]) continue;
            chain_loc[w[2]] = location[var] + elem;
        } else if (n.op == OpLoadOp && n.len >= 4) {
            if (chain_loc.count(w[3])) load_loc[w[2]] = chain_loc[w[3]];
            else if (pvar_loc.count(w[3])) load_loc[w[2]] = pvar_loc[w[3]];          // the value came back out of a local variable
            else if (var_elems.count(w[3])) spoil_var(w[3]);
        } else if (n.op == OpStoreOp && n.len >= 3 && load_loc.count(w[2]) && !chain_loc.count(w[1]) && !var_elems.count(w[1])) {
            auto it = pvar_loc.find(w[1]);                                            // stored into a local variable: later loads of it stand for the attribute
            if (it != pvar_loc.end() && it->second != load_loc[w[2]]) { ++uses[it->second].second; ++uses[load_loc[w[2]]].second; }
            else pvar_loc[w[1]] = load_loc[w[2]];
        }
    }
    for (const Inst& n : insts) {
        const uint32_t* w = &in[n.at];
        if (n.op == OpLoadOp || n.op == OpAccessChainOp || n.op == OpInBoundsAccessChainOp) continue;
        if (n.op == OpStoreOp && n.len >= 3 && pvar_loc.count(w[1])) continue;          // the store into a local variable was followed above
        for (uint32_t k = 1; k < n.len; ++k) {
            auto it = load_loc.find(w[k]);
            if (it == load_loc.end()) continue;
            if (n.op == OpBitcastOp && n.len == 4 && k == 3 && is_int32.count(w[1])) ++uses[it->second].first;
            else ++uses[it->second].second;
        }
    }
    for (const auto& [loc, u] : uses)
        if (u.first > 0 && u.second == 0) {
            SpvIntSlot sl;
            sl.location = loc;
            sl.is_signed = false;
            result.push_back(sl);
        }
    return result;
}

}  // namespace nxrt::nvn::be::gpu

namespace nxrt::nvn::be::gpu {

bool spirv_init_outputs(const std::vector<uint32_t>& in, std::vector<uint32_t>& out) {
    enum : uint32_t { OpLineOp = 8, OpTypeArrayOp = 28, OpConstantOp = 43, OpConstantCompositeOp = 44, OpStoreOp = 62, OpLabelOp = 248,
                      OpNoLineOp = 317, OpEmitVertexOp = 218, OpEmitStreamVertexOp = 220, DecBuiltIn = 11, DecComponent = 31,
                      ModelVertex = 0, ModelTessEval = 2, ModelGeometry = 3 };
    std::vector<Inst> insts;
    if (!spv::decode(in, insts)) return false;
    uint32_t bound = in[3];
    size_t entry_at = 0, first_function = 0;
    uint32_t entries = 0;
    struct Scalar { bool is_float; uint32_t width; };
    std::map<uint32_t, Scalar> scalars;                                   // OpTypeFloat / OpTypeInt id -> kind, width
    std::map<uint32_t, std::pair<uint32_t, uint32_t>> vec_of;             // vector type -> (component type, count)
    std::map<uint32_t, std::pair<uint32_t, uint32_t>> array_of;           // array type -> (element type, length constant id)
    std::map<uint32_t, std::pair<uint32_t, uint32_t>> ptr_of;             // pointer type -> (storage class, pointee)
    std::map<std::pair<uint32_t, uint32_t>, uint32_t> constants;          // (type, value) -> OpConstant id (one-word ones)
    std::map<uint32_t, uint32_t> const_value, location, component;
    std::map<uint32_t, bool> builtin;
    std::vector<std::pair<uint32_t, uint32_t>> output_vars;               // (variable id, pointer type) in declaration order
    for (const Inst& n : insts) {
        const uint32_t* w = &in[n.at];
        if (n.op == OpEntryPoint && n.len >= 4) { if (!entries++) entry_at = n.at; }
        else if (n.op == OpFunction) { if (!first_function) first_function = n.at; }
        else if (n.op == OpTypeFloat && n.len >= 3) scalars[w[1]] = {true, w[2]};
        else if (n.op == OpTypeInt && n.len == 4) scalars[w[1]] = {false, w[2]};
        else if (n.op == OpTypeVector && n.len == 4) vec_of[w[1]] = {w[2], w[3]};
        else if (n.op == OpTypeArrayOp && n.len == 4) array_of[w[1]] = {w[2], w[3]};
        else if (n.op == OpTypePointer && n.len == 4) ptr_of[w[1]] = {w[2], w[3]};
        else if (n.op == OpConstantOp && n.len == 4) { const_value[w[2]] = w[3]; constants.emplace(std::make_pair(w[1], w[3]), w[2]); }
        else if (n.op == OpDecorate && n.len >= 4 && w[2] == DecorationLocation) location[w[1]] = w[3];
        else if (n.op == OpDecorate && n.len >= 4 && w[2] == DecComponent) component[w[1]] = w[3];
        else if (n.op == OpDecorate && n.len >= 3 && w[2] == DecBuiltIn) builtin[w[1]] = true;
        else if (n.op == OpVariable && n.len == 4 && w[3] == StorageOutput && !first_function) output_vars.emplace_back(w[2], w[1]);   // no initializer
    }
    if (entries != 1 || !first_function) return false;
    const uint32_t* ep = &in[entry_at];
    const uint32_t ep_len = in[entry_at] >> 16, model = ep[1], entry_func = ep[2];
    if (model != ModelVertex && model != ModelTessEval && model != ModelGeometry) return false;
    // OpEntryPoint model id name... interface ids: the name is a literal string. Only a variable the entry point lists is stored to (before
    // SPIR-V 1.4 the list must hold every Output variable the entry point uses).
    std::map<uint32_t, bool> in_interface;
    {
        const char* nm = reinterpret_cast<const char*>(&ep[3]);
        size_t chars = 0;
        while (chars < (ep_len - 3) * 4 && nm[chars]) ++chars;
        for (size_t k = 3 + chars / 4 + 1; k < ep_len; ++k) in_interface[ep[k]] = true;
    }

    // The value each output starts with: component 3 is 1, the others 0 (1.0f for a float, 1 for an integer), counted from the variable's
    // Component decoration. An Output array of such vectors gets it in every element. New constants get ids from the bound.
    std::vector<uint32_t> decls;
    auto scalar_const = [&](uint32_t type, uint32_t value) -> uint32_t {
        auto it = constants.find({type, value});
        if (it != constants.end()) return it->second;
        const uint32_t id = bound++;
        decls.insert(decls.end(), {(4u << 16) | OpConstantOp, type, id, value});
        constants[{type, value}] = id;
        return id;
    };
    std::map<std::vector<uint32_t>, uint32_t> composites;                 // (type, constituents...) -> OpConstantComposite id
    auto composite_const = [&](uint32_t type, const std::vector<uint32_t>& parts) -> uint32_t {
        std::vector<uint32_t> key{type};
        key.insert(key.end(), parts.begin(), parts.end());
        auto it = composites.find(key);
        if (it != composites.end()) return it->second;
        const uint32_t id = bound++;
        decls.push_back(((3u + static_cast<uint32_t>(parts.size())) << 16) | OpConstantCompositeOp);
        decls.push_back(type);
        decls.push_back(id);
        decls.insert(decls.end(), parts.begin(), parts.end());
        composites[key] = id;
        return id;
    };
    // the start value of a scalar or vector of 32-bit float / int whose first component sits in slot `first`; 0 for any other type
    auto start_value = [&](uint32_t type, uint32_t first) -> uint32_t {
        uint32_t comp = type, count = 1;
        const bool vector = vec_of.count(type) != 0;
        if (vector) { comp = vec_of[type].first; count = vec_of[type].second; }
        auto sc = scalars.find(comp);
        if (sc == scalars.end() || sc->second.width != 32 || count < 1 || count > 4) return 0;
        const uint32_t one = sc->second.is_float ? 0x3f800000u : 1u;
        std::vector<uint32_t> parts;
        for (uint32_t c = 0; c < count; ++c) parts.push_back(scalar_const(comp, first + c == 3 ? one : 0u));
        return vector ? composite_const(type, parts) : parts[0];
    };
    std::vector<uint32_t> stores;
    for (const auto& [var, ptr] : output_vars) {
        if (!location.count(var) || builtin.count(var) || !in_interface.count(var)) continue;
        auto p = ptr_of.find(ptr);
        if (p == ptr_of.end() || p->second.first != StorageOutput) continue;
        const uint32_t type = p->second.second, first = component.count(var) ? component[var] : 0u;
        uint32_t value = 0;
        if (array_of.count(type)) {
            const auto [elem, len_id] = array_of[type];
            if (!const_value.count(len_id) || const_value[len_id] == 0 || const_value[len_id] > 64) continue;
            const uint32_t e = start_value(elem, first);
            if (!e) continue;
            value = composite_const(type, std::vector<uint32_t>(const_value[len_id], e));
        } else {
            value = start_value(type, first);
        }
        if (value) stores.insert(stores.end(), {(3u << 16) | OpStoreOp, var, value});
    }
    if (stores.empty()) return false;

    // the stores open the entry function, behind the leading OpVariable run of its first block
    size_t insert_at = 0;
    for (size_t k = 0; k < insts.size() && !insert_at; ++k) {
        if (insts[k].op != OpFunction || in[insts[k].at + 2] != entry_func) continue;
        size_t j = k + 1;
        while (j < insts.size() && insts[j].op != OpLabelOp && insts[j].op != OpFunction) ++j;
        if (j >= insts.size() || insts[j].op != OpLabelOp) return false;
        ++j;
        while (j < insts.size() && (insts[j].op == OpVariable || insts[j].op == OpLineOp || insts[j].op == OpNoLineOp)) ++j;
        if (j < insts.size()) insert_at = insts[j].at;
    }
    if (!insert_at) return false;

    out.clear();
    out.reserve(in.size() + decls.size() + stores.size() * 4 + 8);
    out.insert(out.end(), in.begin(), in.begin() + 5);
    for (const Inst& n : insts) {
        if (n.at == first_function) out.insert(out.end(), decls.begin(), decls.end());
        if (n.at == insert_at) out.insert(out.end(), stores.begin(), stores.end());
        out.insert(out.end(), in.begin() + static_cast<std::ptrdiff_t>(n.at), in.begin() + static_cast<std::ptrdiff_t>(n.at + n.len));
        // a geometry shader's outputs are undefined again after every emitted vertex (Vulkan). Maxwell keeps them instead, so a shader that
        // wrote an output once and emitted it twice would read (0,0,0,1) the second time; every GS this game ships rewrites each output
        // before each emit, or returns right after its only one. A shader that relies on it needs Private shadow copies flushed at each emit.
        if (model == ModelGeometry && (n.op == OpEmitVertexOp || n.op == OpEmitStreamVertexOp)) out.insert(out.end(), stores.begin(), stores.end());
    }
    out[3] = bound;
    return true;
}

}  // namespace nxrt::nvn::be::gpu

namespace nxrt::nvn::be::gpu {

bool spirv_base_instance_from_c0(const std::vector<uint32_t>& in, std::vector<uint32_t>& out) {
    enum : uint32_t { OpNameOp = 5, OpConstantOp = 43, OpLoadOp = 61, OpAccessChainOp = 65, OpInBoundsAccessChainOp = 66, OpBitcastOp = 124,
                      DecBuiltIn = 11, BuiltInBaseInstance = 4425, StorageInput = 1, StorageUniform = 2, ModelVertex = 0 };
    std::vector<Inst> insts;
    if (!spv::decode(in, insts)) return false;
    uint32_t bound = in[3];
    bool vertex = false;
    uint32_t base_var = 0;
    std::map<uint32_t, uint32_t> const_value, var_ptr, scalar_width;     // OpConstant value; variable -> pointer type; 32-bit scalar types
    std::map<uint32_t, std::pair<uint32_t, uint32_t>> ptr_of;            // pointer type -> (storage class, pointee)
    std::map<uint32_t, bool> c0_named;
    for (const Inst& n : insts) {
        const uint32_t* w = &in[n.at];
        if (n.op == OpEntryPoint && n.len >= 3) vertex = w[1] == ModelVertex;
        else if (n.op == OpNameOp && n.len >= 3) {
            // "c0" or "<stage>_c0" (the translator's names: vp_c0)
            const char* s = reinterpret_cast<const char*>(&w[2]);
            const size_t cap = (n.len - 2) * 4;
            const size_t len = strnlen(s, cap);
            if (len >= 2 && std::memcmp(s + len - 2, "c0", 2) == 0 && (len == 2 || s[len - 3] == '_')) c0_named[w[1]] = true;
        }
        else if (n.op == OpDecorate && n.len == 4 && w[2] == DecBuiltIn && w[3] == BuiltInBaseInstance) base_var = w[1];
        else if ((n.op == OpTypeInt || n.op == OpTypeFloat) && n.len >= 3 && w[2] == 32) scalar_width[w[1]] = 32;
        else if (n.op == OpTypePointer && n.len == 4) ptr_of[w[1]] = {w[2], w[3]};
        else if (n.op == OpConstantOp && n.len == 4) const_value[w[2]] = w[3];
        else if (n.op == OpVariable && n.len >= 4) var_ptr[w[2]] = w[1];
    }
    if (!vertex || !base_var || !var_ptr.count(base_var)) return false;
    const auto bp = ptr_of.find(var_ptr[base_var]);
    if (bp == ptr_of.end() || bp->second.first != StorageInput || !scalar_width.count(bp->second.second)) return false;
    const uint32_t int_type = bp->second.second;
    // the c[0] variable: a Uniform variable with the translator's c0 name
    std::map<uint32_t, bool> c0_var;
    for (const auto& [v, pt] : var_ptr) {
        const auto p = ptr_of.find(pt);
        if (c0_named.count(v) && p != ptr_of.end() && p->second.first == StorageUniform) c0_var[v] = true;
    }
    if (c0_var.empty()) return false;
    // pointers to c0[0][100].y: member 0 (the vec4 array), element 0x644 / 16, component (0x644 % 16) / 4
    auto is_const = [&](uint32_t id, uint32_t v) { const auto it = const_value.find(id); return it != const_value.end() && it->second == v; };
    std::map<uint32_t, bool> word_ptr;
    for (const Inst& n : insts) {
        const uint32_t* w = &in[n.at];
        if ((n.op == OpAccessChainOp || n.op == OpInBoundsAccessChainOp) && n.len == 7 && c0_var.count(w[3]) && is_const(w[4], 0) &&
            is_const(w[5], 0x644 / 16) && is_const(w[6], (0x644 % 16) / 4))
            word_ptr[w[2]] = true;
    }
    if (word_ptr.empty()) return false;
    std::vector<uint32_t> result;
    result.reserve(in.size() + 8);
    result.insert(result.end(), in.begin(), in.begin() + 5);
    bool changed = false;
    for (const Inst& n : insts) {
        const uint32_t* w = &in[n.at];
        if (n.op == OpLoadOp && n.len >= 4 && word_ptr.count(w[3]) && scalar_width.count(w[1])) {
            // %r = OpLoad %float %c0_word  ->  %t = OpLoad %int %gl_BaseInstance; %r = OpBitcast %float %t
            if (w[1] == int_type) {
                result.insert(result.end(), {(4u << 16) | OpLoadOp, int_type, w[2], base_var});
            } else {
                const uint32_t t = bound++;
                result.insert(result.end(), {(4u << 16) | OpLoadOp, int_type, t, base_var});
                result.insert(result.end(), {(4u << 16) | OpBitcastOp, w[1], w[2], t});
            }
            changed = true;
            continue;
        }
        result.insert(result.end(), in.begin() + static_cast<std::ptrdiff_t>(n.at), in.begin() + static_cast<std::ptrdiff_t>(n.at + n.len));
    }
    if (!changed) return false;
    result[3] = bound;
    out = std::move(result);
    return true;
}

}  // namespace nxrt::nvn::be::gpu

namespace nxrt::nvn::be::gpu {

bool spirv_reduced_precision(const std::vector<uint32_t>& in, std::vector<uint32_t>& out) {
    enum : uint32_t { OpConstantOp = 43, OpLoadOp = 61, OpStoreOp = 62, OpMemberDecorateOp = 72, OpBitcastOp = 124, OpFAddOp = 129,
                      OpFDivOp = 136, DecInvariant = 18, DecBuiltIn = 11, DecNoContraction = 42, BuiltInPosition = 0, ModelFragment = 4,
                      StorageFunction = 7, kOne = 0x3f800000u };
    std::vector<Inst> insts;
    if (!spv::decode(in, insts)) return false;
    bool fragment = false, have_entry = false;
    std::map<uint32_t, bool> f32_type;                   // OpTypeFloat 32 ids
    std::map<uint32_t, uint32_t> f32_const;              // OpConstant of a 32-bit float -> its bits
    std::map<uint32_t, const uint32_t*> def;             // result id -> OpFAdd / OpLoad / OpBitcast defining it
    std::map<uint32_t, bool> function_var;
    std::multimap<uint32_t, uint32_t> stored;            // Function variable -> every object stored to it
    std::vector<uint32_t> divisors;                      // operand 2 of OpFDiv float32 1.0, x
    std::map<uint32_t, bool> invariant;                  // OpDecorate Invariant targets
    std::map<std::pair<uint32_t, uint32_t>, bool> member_invariant;
    for (const Inst& n : insts) {
        const uint32_t* w = &in[n.at];
        if (n.op == OpEntryPoint && n.len >= 3 && !have_entry) {
            have_entry = true;
            fragment = w[1] == ModelFragment;
        } else if (n.op == OpTypeFloat && n.len >= 3 && w[2] == 32) f32_type[w[1]] = true;
        else if (n.op == OpConstantOp && n.len == 4 && f32_type.count(w[1])) f32_const[w[2]] = w[3];
        else if ((n.op == OpFAddOp && n.len == 5) || (n.op == OpLoadOp && n.len >= 4) || (n.op == OpBitcastOp && n.len == 4)) def[w[2]] = w;
        else if (n.op == OpVariable && n.len >= 4 && w[3] == StorageFunction) function_var[w[2]] = true;
        else if (n.op == OpStoreOp && n.len >= 3) stored.insert({w[1], w[2]});
        else if (n.op == OpFDivOp && n.len == 5 && f32_type.count(w[1])) {
            auto c = f32_const.find(w[3]);
            if (c != f32_const.end() && c->second == kOne) divisors.push_back(w[4]);
        } else if (n.op == OpDecorate && n.len == 3 && w[2] == DecInvariant) invariant[w[1]] = true;
        else if (n.op == OpMemberDecorateOp && n.len == 4 && w[3] == DecInvariant) member_invariant[{w[1], w[2]}] = true;
    }
    if (!have_entry) return false;

    // The ForcePreciseEnable adds of a fragment module: walk back from each divisor through bitcasts and Function-variable loads.
    std::map<uint32_t, bool> keep;
    if (fragment) {
        std::vector<uint32_t> todo = divisors;
        std::map<uint32_t, bool> seen;
        while (!todo.empty()) {
            const uint32_t id = todo.back();
            todo.pop_back();
            if (seen[id]) continue;
            seen[id] = true;
            auto d = def.find(id);
            if (d == def.end()) continue;
            const uint32_t* w = d->second;
            const uint32_t op = w[0] & 0xffff;
            if (op == OpBitcastOp) todo.push_back(w[3]);
            else if (op == OpLoadOp && function_var.count(w[3])) {
                auto r = stored.equal_range(w[3]);
                for (auto it = r.first; it != r.second; ++it) todo.push_back(it->second);
            } else if (op == OpFAddOp && f32_type.count(w[1]) && f32_const.count(w[4])) keep[id] = true;
        }
    }

    std::vector<uint32_t> result;
    result.reserve(in.size() + 64);
    result.insert(result.end(), in.begin(), in.begin() + 5);
    bool changed = false;
    for (const Inst& n : insts) {
        const uint32_t* w = &in[n.at];
        if (n.op == OpDecorate && n.len == 3 && w[2] == DecNoContraction && !keep.count(w[1])) {
            changed = true;
            continue;
        }
        if (n.op == OpMemberDecorateOp && n.len == 4 && w[3] == DecNoContraction) {   // the translator never writes one; dropped all the same
            changed = true;
            continue;
        }
        // Invariant goes in front of the BuiltIn decoration, where the translator writes it
        if (n.op == OpDecorate && n.len == 4 && w[2] == DecBuiltIn && w[3] == BuiltInPosition && !invariant.count(w[1])) {
            result.insert(result.end(), {(3u << 16) | OpDecorate, w[1], DecInvariant});
            invariant[w[1]] = true;
            changed = true;
        } else if (n.op == OpMemberDecorateOp && n.len == 5 && w[3] == DecBuiltIn && w[4] == BuiltInPosition &&
                   !member_invariant.count({w[1], w[2]})) {
            result.insert(result.end(), {(4u << 16) | OpMemberDecorateOp, w[1], w[2], DecInvariant});
            member_invariant[{w[1], w[2]}] = true;
            changed = true;
        }
        result.insert(result.end(), in.begin() + static_cast<std::ptrdiff_t>(n.at), in.begin() + static_cast<std::ptrdiff_t>(n.at + n.len));
    }
    if (!changed) return false;
    out.swap(result);
    return true;
}

}  // namespace nxrt::nvn::be::gpu

namespace nxrt::nvn::be::gpu {

// Shadow map blur (spirv_shadow_blur, declared in nvn_spirv_patch.h).
bool spirv_shadow_blur(const std::vector<uint32_t>& in, std::vector<uint32_t>& out, int* taps) {
    enum : uint32_t { OpNameOp = 5, OpExtInstImportOp = 11, OpExtInstOp = 12, OpCapabilityOp = 17, OpTypeBoolOp = 20, OpTypeSampledImageOp = 27, OpConstantOp = 43,
                      OpLoadOp = 61, OpAccessChainOp = 65, OpDecorateOp = 71, OpCompositeConstructOp = 80, OpCompositeExtractOp = 81,
                      OpImageSampleDrefImplicitLodOp = 89, OpImageSampleDrefExplicitLodOp = 90, OpImageOp = 100, OpImageQuerySizeLodOp = 103,
                      OpConvertSToFOp = 111, OpFAddOp = 129, OpFSubOp = 131, OpFMulOp = 133, OpFDivOp = 136, OpFOrdGreaterThanOp = 186,
                      OpPhiOp = 245, OpSelectionMergeOp = 247, OpLabelOp = 248, OpBranchOp = 249, OpBranchConditionalOp = 250,
                      DecBinding = 33, StorageUniformC = 2, ModelFragmentC = 4, CapImageQuery = 50, GlslFAbs = 4 };
    std::vector<Inst> insts;
    if (!spv::decode(in, insts)) return false;
    uint32_t bound = in[3];
    bool fragment = false, has_image_query = false;
    uint32_t f32 = 0, i32 = 0, v2f = 0, v2i = 0, boolean = 0, ptr_u_f32 = 0, glsl = 0, sbuf = 0, first_function = 0;
    std::map<uint32_t, uint32_t> binding, var_ptr, load_var, load_type, image_of_sampled, coord_type;   // variable -> Binding / pointer type; load -> variable / type
    std::map<uint32_t, std::pair<uint32_t, uint32_t>> ptr_of;                                           // pointer type -> (storage class, pointee)
    std::map<uint32_t, bool> named_sbuf;
    auto name_is = [&](const Inst& n, const char* s) {
        return n.len >= 3 && std::strncmp(reinterpret_cast<const char*>(&in[n.at + 2]), s, (n.len - 2) * 4) == 0;
    };
    for (const Inst& n : insts) {
        const uint32_t* w = &in[n.at];
        if (!first_function && n.op == OpFunction) first_function = n.at;
        if (n.op == OpCapabilityOp && n.len == 2 && w[1] == CapImageQuery) has_image_query = true;
        else if (n.op == OpEntryPoint && n.len >= 3) fragment = w[1] == ModelFragmentC;
        else if (n.op == OpExtInstImportOp && name_is(n, "GLSL.std.450")) glsl = w[1];
        else if (n.op == OpNameOp && name_is(n, "support_buffer")) named_sbuf[w[1]] = true;
        else if (n.op == OpDecorateOp && n.len == 4 && w[2] == DecBinding) binding[w[1]] = w[3];
        else if (n.op == OpTypeBoolOp && n.len == 2) boolean = w[1];
        else if (n.op == OpTypeFloat && n.len >= 3 && w[2] == 32) f32 = w[1];
        else if (n.op == OpTypeInt && n.len == 4 && w[2] == 32 && !i32) i32 = w[1];
        else if (n.op == OpTypePointer && n.len == 4) ptr_of[w[1]] = {w[2], w[3]};
        else if (n.op == OpTypeSampledImageOp && n.len == 3) image_of_sampled[w[1]] = w[2];
        else if (n.op == OpVariable && n.len >= 4) var_ptr[w[2]] = w[1];
        else if (n.op == OpLoadOp && n.len >= 4) { load_var[w[2]] = w[3]; load_type[w[2]] = w[1]; }
        else if (n.op == OpCompositeConstructOp && n.len == 5) coord_type[w[2]] = w[1];
    }
    if (!fragment || !glsl || !f32 || !i32 || !first_function) return false;
    for (const Inst& n : insts) {
        const uint32_t* w = &in[n.at];
        if (n.op == OpTypeVector && n.len == 4) {
            if (w[2] == f32 && w[3] == 2) v2f = w[1];
            if (w[2] == i32 && w[3] == 2) v2i = w[1];
        } else if (n.op == OpTypePointer && n.len == 4 && w[2] == StorageUniformC && w[3] == f32) {
            ptr_u_f32 = w[1];
        }
    }
    for (const auto& [v, pt] : var_ptr) {
        const auto p = ptr_of.find(pt);
        if (named_sbuf.count(v) && p != ptr_of.end() && p->second.first == StorageUniformC) sbuf = v;
    }
    if (!sbuf || !v2f) return false;
    // the Dref samples worth a blur: a 2D float coordinate built by OpCompositeConstruct, a sampled image loaded from a numbered variable
    auto wanted = [&](const Inst& n) {
        const uint32_t* w = &in[n.at];
        if ((n.op != OpImageSampleDrefImplicitLodOp && n.op != OpImageSampleDrefExplicitLodOp) || n.len < 6) return false;
        const auto ct = coord_type.find(w[4]);
        const auto lv = load_var.find(w[3]);
        const auto lt = load_type.find(w[3]);
        return ct != coord_type.end() && ct->second == v2f && lv != load_var.end() && binding.count(lv->second) && lt != load_type.end() &&
               image_of_sampled.count(lt->second);
    };
    int count = 0;
    for (const Inst& n : insts) if (wanted(n)) ++count;
    if (!count) return false;

    std::vector<uint32_t> decls, body;
    std::map<uint32_t, uint32_t> fconst, iconst;
    auto fc = [&](float v) {
        uint32_t bits;
        std::memcpy(&bits, &v, 4);
        auto it = fconst.find(bits);
        if (it != fconst.end()) return it->second;
        const uint32_t id = bound++;
        decls.insert(decls.end(), {(4u << 16) | OpConstantOp, f32, id, bits});
        fconst[bits] = id;
        return id;
    };
    auto ic = [&](uint32_t v) {
        auto it = iconst.find(v);
        if (it != iconst.end()) return it->second;
        const uint32_t id = bound++;
        decls.insert(decls.end(), {(4u << 16) | OpConstantOp, i32, id, v});
        iconst[v] = id;
        return id;
    };
    if (!v2i) {
        v2i = bound++;
        decls.insert(decls.end(), {(4u << 16) | OpTypeVector, v2i, i32, 2u});
    }
    if (!boolean) {
        boolean = bound++;
        decls.insert(decls.end(), {(2u << 16) | OpTypeBoolOp, boolean});
    }
    if (!ptr_u_f32) {
        ptr_u_f32 = bound++;
        decls.insert(decls.end(), {(4u << 16) | OpTypePointer, ptr_u_f32, StorageUniformC, f32});
    }
    const uint32_t c_zero = fc(0.0f), c_one = fc(1.0f), c_third = fc(1.0f / 3.0f), c_ninth = fc(1.0f / 9.0f), i_member = ic(5), i_zero = ic(0);

    auto emit = [&](std::initializer_list<uint32_t> l) { body.insert(body.end(), l.begin(), l.end()); };
    auto bin = [&](uint32_t op, uint32_t type, uint32_t a, uint32_t b) {
        const uint32_t id = bound++;
        emit({(5u << 16) | op, type, id, a, b});
        return id;
    };

    // the module up to the first function, with the ImageQuery capability added when it is missing
    std::vector<uint32_t> head(in.begin(), in.begin() + 5);
    if (!has_image_query) head.insert(head.end(), {(2u << 16) | OpCapabilityOp, CapImageQuery});
    for (const Inst& n : insts) {
        if (n.at == first_function) break;
        head.insert(head.end(), in.begin() + static_cast<std::ptrdiff_t>(n.at), in.begin() + static_cast<std::ptrdiff_t>(n.at + n.len));
    }
    bool in_functions = false;
    for (const Inst& n : insts) {
        const uint32_t* w = &in[n.at];
        if (n.at == first_function) in_functions = true;
        if (!in_functions) continue;
        if (!wanted(n)) {
            body.insert(body.end(), in.begin() + static_cast<std::ptrdiff_t>(n.at), in.begin() + static_cast<std::ptrdiff_t>(n.at + n.len));
            continue;
        }
        const uint32_t counter = binding[load_var[w[3]]] % 64u;     // the texture's index among the shader's textures (support_for_draw's slot is 1 + this)
        const uint32_t img_type = image_of_sampled[load_type[w[3]]];
        // S: the texture's scale (render_scale[1 + i]; 1 for a map at the size the game made it with)
        const uint32_t ptr = bound++;
        emit({(6u << 16) | OpAccessChainOp, ptr_u_f32, ptr, sbuf, i_member, ic(1u + counter)});
        const uint32_t sc_raw = bound++;
        emit({(4u << 16) | OpLoadOp, f32, sc_raw, ptr});
        const uint32_t sc = bound++;
        emit({(6u << 16) | OpExtInstOp, f32, sc, glsl, GlslFAbs, sc_raw});
        const uint32_t more = bin(OpFOrdGreaterThanOp, boolean, sc, c_one);
        const uint32_t l_then = bound++, l_else = bound++, l_merge = bound++;
        emit({(3u << 16) | OpSelectionMergeOp, l_merge, 0u});
        emit({(4u << 16) | OpBranchConditionalOp, more, l_then, l_else});
        // S > 1: the average of 3 x 3 samples a third of a texel of the size the game made the map with (S / 3 / size) apart, centred on the
        // coordinate; the game's 16 samples are a whole such texel apart and the footprints of a map made larger no longer meet
        emit({(2u << 16) | OpLabelOp, l_then});
        const uint32_t img = bound++;
        emit({(4u << 16) | OpImageOp, img_type, img, w[3]});
        const uint32_t sz = bound++;
        emit({(5u << 16) | OpImageQuerySizeLodOp, v2i, sz, img, i_zero});
        const uint32_t sx = bound++, sxf = bound++;
        emit({(5u << 16) | OpCompositeExtractOp, i32, sx, sz, 0u});
        emit({(4u << 16) | OpConvertSToFOp, f32, sxf, sx});
        const uint32_t pos = bin(OpFDivOp, f32, bin(OpFMulOp, f32, sc, c_third), sxf);
        const uint32_t neg = bin(OpFSubOp, f32, c_zero, pos);
        const uint32_t step[3] = {neg, c_zero, pos};
        uint32_t sum = 0;
        for (int j = 0; j < 9; ++j) {
            const uint32_t off = bound++;
            emit({(5u << 16) | OpCompositeConstructOp, v2f, off, step[j % 3], step[j / 3]});
            const uint32_t nc = bin(OpFAddOp, v2f, w[4], off);
            const uint32_t r = bound++;
            for (uint32_t i = 0; i < n.len; ++i) body.push_back(i == 4 ? nc : (i == 2 ? r : w[i]));
            sum = sum ? bin(OpFAddOp, f32, sum, r) : r;
        }
        const uint32_t avg = bin(OpFMulOp, f32, sum, c_ninth);
        emit({(2u << 16) | OpBranchOp, l_merge});
        // S = 1: the sample as it was
        emit({(2u << 16) | OpLabelOp, l_else});
        const uint32_t plain = bound++;
        for (uint32_t i = 0; i < n.len; ++i) body.push_back(i == 2 ? plain : w[i]);
        emit({(2u << 16) | OpBranchOp, l_merge});
        emit({(2u << 16) | OpLabelOp, l_merge});
        emit({(7u << 16) | OpPhiOp, w[1], w[2], avg, l_then, plain, l_else});
    }
    out = std::move(head);
    out.insert(out.end(), decls.begin(), decls.end());
    out.insert(out.end(), body.begin(), body.end());
    out[3] = bound;
    if (taps) *taps = count;
    return true;
}

}  // namespace nxrt::nvn::be::gpu
