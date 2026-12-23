// SPDX-License-Identifier: GPL-3.0-or-later
// The shared part of the shadow map rewrites; see nvn_spirv_frag_module.h.
#include "nvn_spirv_frag_module.h"

#include <algorithm>
#include <cstring>
#include <set>

namespace nxrt::nvn::be::gpu::shadow {
using namespace spv;
namespace {

enum : uint32_t {
    OpTypeForwardPointer = 39, DecorationRelaxedPrecision = 0, DecorationBlock = 2, DecorationVolatile = 21, DecorationCoherent = 23,
    DecorationNonUniform = 5300,
};

// The words the rewrites read without looking at the length again.
uint32_t min_length(uint32_t op) {
    switch (op) {
        case OpBranch: return 2;
        case OpTypeFloat: case OpTypeSampledImage: case OpStore: case OpDecorate: case OpSelectionMerge: return 3;
        case OpEntryPoint: case OpTypeInt: case OpTypeVector: case OpTypePointer: case OpConstant: case OpVariable: case OpLoad:
        case OpAccessChain: case OpCopyObject: case OpLogicalNot: case OpBitcast: case OpFNegate: case OpConvertSToF:
        case OpBranchConditional: return 4;
        case OpTypeImage: case OpFunction: case OpExtInst: case OpFAdd: case OpFMul: case OpFDiv: case OpShiftLeftLogical:
        case OpBitwiseOr: return 5;
        case OpSelect: case OpBitFieldUExtract: case OpImageSampleDrefImplicitLod: return 6;
        default: return op >= OpTypeVoid && op <= OpTypeForwardPointer ? 2 : has_result(op) ? 3 : 1;
    }
}

}  // namespace

bool Module::parse(bool loops) {
    if (in.size() < 5 || !in[3] || in[3] > MaxBound || !decode(in, insts)) return false;
    bound = in[3];
    ids.assign(bound, {});
    size_t begin = 0, end = 0;
    if (!read_declarations(begin, end) || !graph.build(in, insts, begin, end, loops)) return false;
    read_function();
    return true;
}

bool Module::read_declarations(size_t& begin, size_t& end) {
    const auto valid = [this](uint32_t x) { return x > 0 && x < bound; };
    uint32_t entry = 0;
    first_type = first_function = insts.size();
    for (size_t i = 0; i < insts.size(); ++i) {
        const uint32_t* w = words(i);
        const auto [at, op, len] = insts[i];
        if (op == OpGroupDecorate || len < min_length(op)) return false;
        const bool type = op >= OpTypeVoid && op <= OpTypeForwardPointer;
        if (type || has_result(op) || op == OpConstant || (len == 3 && (op == OpConstantTrue || op == OpConstantFalse))) {
            const uint32_t result = w[type ? 1 : 2];
            if (!valid(result)) return false;
            ids[result].inst = i;
        }
        if (type) first_type = std::min(first_type, i);
        if (op == OpExtInstImport && len >= 5 && std::memcmp(&w[2], "GLSL.std.450", 12) == 0) glsl = w[1];
        else if (op == OpEntryPoint && w[1] == ModelFragment) entry = w[2];
        else if (op == OpDecorate && valid(w[1])) {
            Id& x = ids[w[1]];
            if (w[2] == DecorationRelaxedPrecision || w[2] == DecorationVolatile || w[2] == DecorationCoherent || w[2] == DecorationNonUniform)
                x.loose = true;
            else if (w[2] == DecorationBlock) x.block_struct = true;
            else if (w[2] == DecorationNoContraction) x.no_contraction = true;
        }
        else if (op == OpTypeBool) bool_type = w[1];
        else if (op == OpTypeInt && w[2] == 32) (w[3] == 1 ? int_type : uint_type) = w[1];
        else if (op == OpTypeFloat && w[2] == 32) float_type = w[1];
        else if (op == OpTypeVector && w[2] == float_type && w[3] == 2) vec2_type = w[1];
        else if (op == OpTypeVector && w[2] == float_type && w[3] == 4) vec4_type = w[1];
        else if (op == OpFunction) {
            first_function = std::min(first_function, i);
            if (entry && w[2] == entry) begin = i;
        }
        else if (op == OpFunctionEnd && begin && !end) end = i;
    }
    return begin && end;
}

void Module::read_function() {
    for (size_t b = 0; b < graph.blocks.size(); ++b) {
        for (size_t i = graph.blocks[b].beg + 1; i < graph.blocks[b].end; ++i) {
            const uint32_t* w = words(i);
            const auto [at, op, len] = insts[i];
            if (has_result(op)) ids[w[2]].block = int(b);
            if (op == OpVariable) {                  // all of them come before the first use
                if (const uint32_t type = len == 4 ? pointee(w[2], StorageFunction) : 0) locals[w[2]].type = type;
                continue;
            }
            for (uint32_t k = has_result(op) ? 3 : 1; k < len; ++k) {
                if (!is_id(op, len, k) || !w[k] || w[k] >= bound) continue;
                ++ids[w[k]].uses;
                const auto it = locals.find(w[k]);
                if (it == locals.end()) continue;
                if (op == OpLoad && len == 4) it->second.loads.push_back({int(b), i});
                else if (op == OpStore && len == 3 && k == 1) it->second.stores.push_back({int(b), i});
                else locals.erase(it);
            }
        }
    }
}

bool Module::is_glsl(size_t inst, uint32_t which, uint32_t operands) const {
    const uint32_t* w = words(inst);
    return insts[inst].op == OpExtInst && insts[inst].len == 5 + operands && glsl && w[3] == glsl && w[4] == which;
}

bool Module::is_float(uint32_t x, uint32_t bits) const { return op(x) == OpConstant && def(x)[1] == float_type && def(x)[3] == bits; }

bool Module::is_int(uint32_t x) const { return op(x) == OpConstant && (def(x)[1] == int_type || def(x)[1] == uint_type); }

uint32_t Module::pointee(uint32_t variable, uint32_t storage) const {
    if (op(variable) != OpVariable || id(variable).loose || def(variable)[3] != storage) return 0;
    const uint32_t pointer = def(variable)[1];
    return op(pointer) == OpTypePointer && def(pointer)[2] == storage ? def(pointer)[3] : 0;
}

bool Module::is_uniform_block(uint32_t x) const { return id(pointee(x, StorageUniform)).block_struct; }

bool Module::slice(uint32_t root, int block, const std::function<bool(uint32_t)>& readable, const std::function<bool(size_t)>& allowed,
                   std::vector<size_t>& out) const {
    std::set<size_t> found;
    std::vector<uint32_t> work{root};
    while (!work.empty()) {
        const uint32_t x = work.back();
        work.pop_back();
        if (op(x) == OpConstant || op(x) == OpConstantTrue || op(x) == OpConstantFalse || is_uniform_block(x)) continue;
        if (id(x).block != block) return false;
        const size_t i = id(x).inst;
        if (!found.insert(i).second) continue;
        const uint32_t* w = words(i);
        const uint32_t code = insts[i].op, len = insts[i].len;
        if (code == OpLoad) {
            if (len != 4) return false;
            if (local(w[3])) {
                if (!readable(w[3])) return false;
            } else if (op(w[3]) == OpAccessChain) work.push_back(w[3]);
            else return false;
            continue;
        }
        if (!allowed(i) || (code == OpAccessChain && !is_uniform_block(w[3]))) return false;
        for (uint32_t k = code == OpExtInst ? 5 : 3; k < len; ++k)
            if (is_id(code, len, k)) work.push_back(w[k]);
    }
    out.assign(found.begin(), found.end());
    return !out.empty();
}

bool is_pure(uint32_t op) {
    return has_result(op) && op != OpFunctionCall && op != OpVariable && !(op >= OpDPdx && op <= OpFwidthCoarse) && op != OpAtomicLoad &&
           !(op >= OpAtomicExchange && op <= OpAtomicXor) && !(op >= OpGroupNonUniformElect && op <= OpGroupNonUniformQuadSwap);
}

Edit::Edit(const Module& module) : m(module), bound(module.bound), gone(module.insts.size(), 0), gone_id_(module.bound, 0) {
    for (size_t i = 0; i < m.first_function; ++i)
        if (m.insts[i].op == OpConstant && m.insts[i].len == 4) known_[{m.words(i)[1], m.words(i)[3]}] = m.words(i)[2];
}

uint32_t Edit::constant(uint32_t type, uint32_t value) {
    const auto [it, added] = known_.try_emplace({type, value}, bound);
    if (added) constants_.insert(constants_.end(), {head(OpConstant, 4), type, new_id(), value});
    return it->second;
}

void Edit::no_contraction(uint32_t x) { decorations_.insert(decorations_.end(), {head(OpDecorate, 3), x, DecorationNoContraction}); }

void Edit::drop(size_t inst) {
    gone[inst] = 1;
    if (has_result(m.insts[inst].op)) gone_id_[m.words(inst)[2]] = 1;
}

Words Edit::finish() const {
    Words out(m.in.begin(), m.in.begin() + 5);
    out[3] = bound;
    const auto append = [&out](const Words& code) { out.insert(out.end(), code.begin(), code.end()); };
    for (size_t i = 0; i < m.insts.size(); ++i) {
        if (i == m.first_type) append(decorations_);
        if (i == m.first_function) append(constants_);
        if (const auto it = before.find(i); it != before.end()) append(it->second);
        const uint32_t* w = m.words(i);
        const auto [at, op, len] = m.insts[i];
        if (gone[i] || ((op == OpName || op == OpDecorate) && len >= 3 && w[1] < m.bound && gone_id_[w[1]])) continue;
        out.insert(out.end(), w, w + len);
        if (op != OpPhi) continue;
        for (size_t k = out.size() - len + 4; k < out.size(); k += 2)
            if (const auto it = phi_parent.find(out[k]); it != phi_parent.end()) out[k] = it->second;
    }
    return out;
}

void Code::raw(uint32_t op, std::initializer_list<uint32_t> operands) {
    words.push_back(head(op, uint32_t(operands.size()) + 1));
    words.insert(words.end(), operands);
}

uint32_t Code::add(uint32_t op, uint32_t type, std::initializer_list<uint32_t> operands) {
    const uint32_t result = edit.new_id();
    words.insert(words.end(), {head(op, uint32_t(operands.size()) + 3), type, result});
    words.insert(words.end(), operands);
    return result;
}

uint32_t Code::exact(uint32_t op, uint32_t type, std::initializer_list<uint32_t> operands) {
    const uint32_t result = add(op, type, operands);
    edit.no_contraction(result);
    return result;
}

uint32_t Code::glsl(uint32_t which, uint32_t type, std::initializer_list<uint32_t> operands) {
    const uint32_t result = edit.new_id();
    words.insert(words.end(), {head(OpExtInst, uint32_t(operands.size()) + 5), type, result, edit.m.glsl, which});
    words.insert(words.end(), operands);
    return result;
}

uint32_t Code::copy(const std::vector<size_t>& slice, uint32_t root) {
    std::unordered_map<uint32_t, uint32_t> renamed;
    for (size_t i : slice) {
        const uint32_t* w = edit.m.words(i);
        const auto [at, op, len] = edit.m.insts[i];
        const size_t start = words.size();
        words.insert(words.end(), w, w + len);
        const uint32_t result = renamed[w[2]] = words[start + 2] = edit.new_id();
        if (edit.m.id(w[2]).no_contraction) edit.no_contraction(result);
        for (uint32_t k = op == OpExtInst ? 5 : 3; k < len; ++k)
            if (const auto it = renamed.find(w[k]); is_id(op, len, k) && it != renamed.end()) words[start + k] = it->second;
    }
    return renamed[root];
}

}  // namespace nxrt::nvn::be::gpu::shadow
