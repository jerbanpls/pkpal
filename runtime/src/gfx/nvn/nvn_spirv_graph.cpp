// SPDX-License-Identifier: GPL-3.0-or-later
// The shared part of the fragment shader rewrites; see nvn_spirv_graph.h.
#include "nvn_spirv_graph.h"

#include <algorithm>
#include <bit>
#include <map>
#include <utility>

namespace nxrt::nvn::be::gpu::spv {

bool decode(const Words& in, std::vector<Inst>& out) {
    if (in.size() < 5 || in[0] != Magic) return false;
    out.clear();
    out.reserve(in.size() / 4);
    for (size_t i = 5; i < in.size();) {
        const uint32_t len = in[i] >> 16;
        if (!len || len > in.size() - i) return false;
        out.push_back({i, in[i] & 0xffffu, len});
        i += len;
    }
    return true;
}

bool is_id(uint32_t op, uint32_t len, uint32_t k) {
    if (k < 1 || k >= len) return false;
    switch (op) {
        case OpName: case OpMemberName: case OpString: case OpLine: case OpExtension: case OpExtInstImport: case OpMemoryModel:
        case OpExecutionMode: case OpCapability: case OpConstant: case OpConstantComposite: case OpDecorate: case OpMemberDecorate:
        case OpNoLine: return false;                                                // never looked into by the rewrites
        case OpLoad: case OpCompositeExtract: return k == 3;
        case OpStore: case OpCopyMemory: case OpLoopMerge: return k <= 2;
        case OpVectorShuffle: case OpCompositeInsert: return k == 3 || k == 4;
        case OpExtInst: return k == 3 || k >= 5;
        case OpSelectionMerge: return k == 1;
        case OpBranchConditional: return k <= 3;
        case OpSwitch: return k <= 2 || (k >= 4 && !(k & 1));
        case OpImageSampleDrefImplicitLod: case OpImageSampleDrefExplicitLod: case OpImageSampleProjDrefImplicitLod:
        case OpImageSampleProjDrefExplicitLod: case OpImageGather: case OpImageDrefGather: case OpImageSparseSampleDrefImplicitLod:
        case OpImageSparseSampleDrefExplicitLod: case OpImageSparseSampleProjDrefImplicitLod: case OpImageSparseSampleProjDrefExplicitLod:
        case OpImageSparseGather: case OpImageSparseDrefGather: return k != 6;      // the image operand mask
        case OpImageWrite: return k != 4;
        default: break;
    }
    if ((op >= OpImageSampleImplicitLod && op <= OpImageRead) || (op >= OpImageSparseSampleImplicitLod && op <= OpImageSparseFetch)) return k != 5;
    if (op >= OpGroupNonUniformIAdd && op <= OpGroupNonUniformLogicalXor) return k != 4;   // the group operation
    return true;
}

bool has_result(uint32_t op) {
    const auto in = [op](uint32_t a, uint32_t b) { return op >= a && op <= b; };
    return op == OpExtInst || op == OpFunctionCall || op == OpVariable || op == OpLoad || in(OpAccessChain, OpArrayLength) ||
           (in(OpVectorExtractDynamic, OpImageQuerySamples) && op != OpImageWrite) || in(OpConvertFToU, OpFwidthCoarse) ||
           op == OpAtomicLoad || in(OpAtomicExchange, OpAtomicXor) || op == OpPhi ||
           in(OpImageSparseSampleImplicitLod, OpImageSparseTexelsResident) || in(OpGroupNonUniformElect, OpGroupNonUniformQuadSwap) ||
           op == OpCopyLogical;
}

bool Graph::dominates(int d, int b) const {
    if (b < 0 || d < 0 || !reachable[b] || !reachable[d]) return false;
    return (dom_[size_t(b) * words_ + size_t(d) / 64] >> (size_t(d) & 63)) & 1;
}

int Graph::common_dominator(const std::vector<int>& bs) const {
    if (bs.empty()) return -1;
    for (int b : bs)
        if (b < 0 || !reachable[b]) return -1;
    int cur = bs[0];
    for (int b : bs)
        while (cur >= 0 && !dominates(cur, b)) cur = idom[cur];
    return cur;
}

Known add_constant(Known x, uint32_t c) {
    const uint32_t lo = x.one + c, hi = ~x.zero + c;
    const uint32_t known = (x.zero | x.one) & ~((lo ^ x.one) ^ (hi ^ ~x.zero));
    return {known & ~lo, known & lo};
}

constexpr size_t MaxBlocks = 8192;       // the dominator search is quadratic in the worst case; the largest shaders seen have about 3,000 blocks

bool Graph::build(const Words& in, const std::vector<Inst>& insts, size_t first, size_t last, bool loops) {
    const uint32_t bound = in[3];
    const auto valid = [bound](uint32_t id) { return id > 0 && id < bound; };
    std::vector<uint8_t> wide(bound, 0);              // 64-bit integer types: a switch on one has two-word literals
    std::vector<uint32_t> type_of(bound, 0);
    for (const Inst& i : insts) {
        const uint32_t* w = &in[i.at];
        if (i.op == OpTypeInt && i.len == 4 && w[2] == 64 && valid(w[1])) wide[w[1]] = 1;
        else if ((i.op == OpConstant || has_result(i.op)) && i.len >= 3 && valid(w[1]) && valid(w[2])) type_of[w[2]] = w[1];
    }
    blocks.clear();
    block_of.assign(bound, -1);
    for (size_t i = first + 1; i < last; ++i) {
        if (insts[i].op != OpLabel || insts[i].len != 2) continue;
        const uint32_t id = in[insts[i].at + 1];
        if (!valid(id) || block_of[id] >= 0) return false;
        if (!blocks.empty()) blocks.back().end = i;
        block_of[id] = int(blocks.size());
        blocks.push_back({id, i, last, {}, {}});
    }
    if (blocks.empty() || blocks.size() > MaxBlocks) return false;
    for (size_t b = 0; b < blocks.size(); ++b) {
        if (blocks[b].end <= blocks[b].beg + 1) return false;
        const Inst& term = insts[blocks[b].end - 1];
        const uint32_t* w = &in[term.at];
        const auto edge = [&](uint32_t label) {
            const int s = valid(label) ? block_of[label] : -1;
            auto& ss = blocks[b].succs;
            if (s < 0 || std::find(ss.begin(), ss.end(), s) != ss.end()) return;
            ss.push_back(s);
            blocks[s].preds.push_back(int(b));
        };
        if (term.op == OpBranch && term.len == 2) edge(w[1]);
        else if (term.op == OpBranchConditional && term.len >= 4) { edge(w[2]); edge(w[3]); }
        else if (term.op == OpSwitch && term.len >= 3) {
            if (valid(w[1]) && valid(type_of[w[1]]) && wide[type_of[w[1]]]) return false;
            edge(w[2]);
            for (uint32_t k = 4; k < term.len; k += 2) edge(w[k]);
        }
    }
    reachable.assign(blocks.size(), 0);
    order.clear();
    std::vector<std::pair<int, size_t>> stack{{0, 0}};
    reachable[0] = 1;
    while (!stack.empty()) {
        const int b = stack.back().first;
        if (stack.back().second == blocks[b].succs.size()) {
            order.push_back(b);
            stack.pop_back();
            continue;
        }
        const int s = blocks[b].succs[stack.back().second++];
        if (!reachable[s]) {
            reachable[s] = 1;
            stack.push_back({s, 0});
        }
    }
    std::reverse(order.begin(), order.end());
    find_dominators();
    if (loops) find_loops();
    return true;
}

void Graph::find_dominators() {
    const size_t n = blocks.size();
    words_ = (n + 63) / 64;
    dom_.assign(n * words_, ~0ull);
    std::fill_n(dom_.begin(), words_, 0ull);
    dom_[0] = 1;
    std::vector<uint64_t> meet(words_);
    for (bool changed = true; changed;) {
        changed = false;
        for (int b : order) {
            if (b == 0) continue;
            std::fill(meet.begin(), meet.end(), ~0ull);
            for (int p : blocks[b].preds)
                if (reachable[p])
                    for (size_t k = 0; k < words_; ++k) meet[k] &= dom_[size_t(p) * words_ + k];
            meet[size_t(b) / 64] |= 1ull << (size_t(b) & 63);
            const auto own = dom_.begin() + static_cast<std::ptrdiff_t>(size_t(b) * words_);
            if (!std::equal(meet.begin(), meet.end(), own)) {
                std::copy(meet.begin(), meet.end(), own);
                changed = true;
            }
        }
    }
    // Of a block's dominators the nearest one has the most dominators of its own.
    std::vector<int> count(n, 0);
    for (int b : order)
        for (size_t k = 0; k < words_; ++k) count[b] += std::popcount(dom_[size_t(b) * words_ + k]);
    idom.assign(n, -1);
    for (int b : order)
        for (size_t k = 0; k < words_; ++k)
            for (uint64_t left = dom_[size_t(b) * words_ + k]; left; left &= left - 1) {
                const int d = int(k * 64) + std::countr_zero(left);
                if (d != b && (idom[b] < 0 || count[d] > count[idom[b]])) idom[b] = d;
            }
}

void Graph::find_loops() {
    loop_depth.assign(blocks.size(), 0);
    std::map<int, std::vector<int>> back;             // loop header -> blocks that branch back to it
    for (int b : order)
        for (int s : blocks[b].succs)
            if (dominates(s, b)) back[s].push_back(b);
    for (const auto& [header, tails] : back) {
        std::vector<uint8_t> inside(blocks.size(), 0);
        std::vector<int> work;
        const auto add = [&](int b) { if (reachable[b] && !inside[b]) { inside[b] = 1; work.push_back(b); } };
        inside[header] = 1;
        for (int t : tails) add(t);
        while (!work.empty()) {
            const int b = work.back();
            work.pop_back();
            for (int p : blocks[b].preds) add(p);
        }
        for (size_t b = 0; b < blocks.size(); ++b) loop_depth[b] += inside[b];
    }
}

}  // namespace nxrt::nvn::be::gpu::spv
