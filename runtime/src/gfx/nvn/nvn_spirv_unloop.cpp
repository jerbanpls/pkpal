// SPDX-License-Identifier: GPL-3.0-or-later
// spirv_unloop_two_stage (declaration and contract in nvn_spirv_patch.h): a vertex module's two nested dispatch loops as plain selections.
//
// The translator writes "take one of three paths, then the common tail" as two loops steered by three local bool flags:
//
//   h1: loop (merge m1, continue c1)          c1: back to h1 while v1
//     b1: if (cond1 && !v1) t1.. (sets v1)    -> sm1 -> c1: one more round, in which f1 goes straight to the tail ff2
//     else f1: if (!v1) tf1..; ff1:
//       h2: loop (merge m2, continue c2)      c2: back to h2 while v2 || v3
//         b2: if (cond2 && no flag) t2.. (sets v2 or v3) -> sm2 -> c2: one more round, in which f2 goes to tf2
//         else f2: if (!v1) tf2..; ff2: tail, return
//
// Every second round only skips. The result enters tf2 and ff2 directly: b1 selects t1 or f1 and merges at ff2, b2 selects t2 or tf2 and
// merges at tf2; the loops, f2, sm1, sm2 and both continue blocks go.
//
// Proven before anything is changed (names as above), otherwise the module is left alone:
//  - one function, no calls, control barriers, group operations or Volatile decorations; the flags are only loaded and stored, never
//    passed on;
//  - every block belongs to exactly one part of the sketch, and no part has a cycle of its own;
//  - the flags' values, followed through every part: all false at h1 and ff1, v1 true at sm1, v1 false and v2 or v3 true at sm2;
//  - cond1 is false while v1 is set and cond2 while any flag is set, so a second round takes the path the sketch says;
//  - what is dropped or no longer run twice has no side effect, memory barrier or volatile access, no value of it is used
//    elsewhere, and the tail never reads a flag;
//  - the selections that stay are still properly nested, with one header per merge block.
#include "nvn_spirv_patch.h"

#include <algorithm>
#include <cstdint>
#include <utility>
#include <vector>

namespace nxrt::nvn::be::gpu {
namespace {

enum : uint32_t {
    SpvMagic = 0x07230203u, MaxBound = 1u << 22, OpName = 5, OpMemberName = 6, OpLine = 8, OpExtInst = 12, OpEntryPoint = 15,
    OpTypeBool = 20, OpTypePointer = 32, OpConstantTrue = 41, OpConstantFalse = 42, OpFunction = 54, OpFunctionParameter = 55,
    OpFunctionEnd = 56, OpFunctionCall = 57, OpVariable = 59, OpLoad = 61, OpStore = 62, OpAccessChain = 65, OpPtrAccessChain = 67,
    OpDecorate = 71, OpMemberDecorate = 72, OpDecorationGroup = 73, OpGroupDecorate = 74, OpGroupMemberDecorate = 75, OpVectorShuffle = 79,
    OpCompositeConstruct = 80, OpCompositeExtract = 81, OpCompositeInsert = 82, OpCopyObject = 83, OpConvertFToU = 109, OpBitcast = 124,
    OpSNegate = 126, OpSMulExtended = 152, OpAny = 154, OpLogicalOr = 166, OpLogicalAnd = 167, OpLogicalNot = 168,
    OpFOrdGreaterThanEqual = 190, OpShiftRightLogical = 194, OpBitCount = 205, OpControlBarrier = 224, OpPhi = 245, OpLoopMerge = 246,
    OpSelectionMerge = 247, OpLabel = 248, OpBranch = 249, OpBranchConditional = 250, OpReturn = 253, OpGroupWaitEvents = 260,
    OpGroupSMax = 271, OpExecutionModeId = 331, OpDecorateId = 332, OpGroupNonUniformElect = 333, OpGroupNonUniformQuadSwap = 366,
    OpSubgroupBallotKHR = 4421, OpSubgroupFirstInvocationKHR = 4422, OpSubgroupAllKHR = 4428, OpSubgroupReadInvocationKHR = 4432,
    OpGroupNonUniformQuadAllKHR = 5110, OpGroupNonUniformQuadAnyKHR = 5111, OpGroupNonUniformPartitionEXT = 5296,
    OpDecorateString = 5632, OpMemberDecorateString = 5633,
    DecorationVolatile = 21, StorageFunction = 7, ModelVertex = 0, MemAligned = 2, MemNontemporal = 4,
};

enum Region : uint8_t {
    Unvisited = 0, Entry = 1, Then1 = 2, Else1Body = 3, Then2 = 4, Else2Body = 5, Tail = 6,
    KeptCtrl = 10, DropCtrl = 11, DropCont2 = 12, DropCont1 = 13,
};

struct Inst { const uint32_t* w; uint32_t op, len; };
struct Block { uint32_t id; size_t beg, end; };

uint8_t bit8(uint32_t k) { return static_cast<uint8_t>(1u << k); }
bool is_branch_dst(uint32_t op, uint32_t j) { return (op == OpBranch && j == 1) || (op == OpBranchConditional && (j == 2 || j == 3)); }
bool plain_mem_op(const uint32_t* w, uint32_t len, uint32_t idx) { return len <= idx || (w[idx] & ~(MemAligned | MemNontemporal)) == 0; }

bool decode(const std::vector<uint32_t>& w, std::vector<Inst>& ins) {
    for (size_t i = 5; i < w.size();) {
        const uint32_t len = w[i] >> 16;
        if (!len || len > w.size() - i) return false;
        ins.push_back({&w[i], w[i] & 0xffffu, len});
        i += len;
    }
    return true;
}

bool is_literal(const uint32_t* w, uint32_t op, uint32_t len, uint32_t j) {
    return (op == OpLine && j >= 2) || (op == OpExtInst && j == 4) || (op == OpVariable && j == 3) ||
           (op == OpLoad && (j == 4 || (j > 4 && plain_mem_op(w, len, 4)))) ||
           (op == OpStore && (j == 3 || (j > 3 && plain_mem_op(w, len, 3)))) ||
           (op == OpVectorShuffle && j >= 5) || (op == OpCompositeExtract && j >= 4) || (op == OpCompositeInsert && j >= 5) ||
           (op == OpLoopMerge && j >= 3) || (op == OpSelectionMerge && j >= 2) || (op == OpBranchConditional && j >= 4);
}

bool is_forbidden_fn_op(uint32_t op) {
    return op == OpFunctionParameter || op == OpFunctionCall || op == OpControlBarrier || op == OpEntryPoint ||
           op == OpDecorationGroup || op == OpGroupDecorate || op == OpGroupMemberDecorate || op == OpDecorate ||
           op == OpMemberDecorate || op == OpDecorateId || op == OpDecorateString || op == OpMemberDecorateString ||
           op == OpExecutionModeId || (op >= OpGroupWaitEvents && op <= OpGroupSMax) ||
           (op >= OpGroupNonUniformElect && op <= OpGroupNonUniformQuadSwap) ||
           op == OpSubgroupBallotKHR || op == OpSubgroupFirstInvocationKHR ||
           (op >= OpSubgroupAllKHR && op <= OpSubgroupReadInvocationKHR) ||
           op == OpGroupNonUniformQuadAllKHR || op == OpGroupNonUniformQuadAnyKHR || op == OpGroupNonUniformPartitionEXT;
}

bool is_pure_cond_op(uint32_t op) {
    return op == OpLoad || (op >= OpAccessChain && op <= OpPtrAccessChain) || (op >= OpCompositeConstruct && op <= OpCopyObject) ||
           (op >= OpConvertFToU && op <= OpBitcast) || (op >= OpSNegate && op <= OpSMulExtended) ||
           (op >= OpAny && op <= OpFOrdGreaterThanEqual) || (op >= OpShiftRightLogical && op <= OpBitCount);
}

struct Unloop {
    const std::vector<uint32_t>& in;
    uint32_t bound = 0, h1 = 0, m1 = 0, c1 = 0, h2 = 0, m2 = 0, c2 = 0, b1 = 0, b2 = 0;
    uint32_t sm1 = 0, cond1 = 0, t1 = 0, f1 = 0, sm2 = 0, cond2 = 0, t2 = 0, f2 = 0;
    uint32_t tf1 = 0, ff1 = 0, tf2 = 0, ff2 = 0, v1 = 0, v2 = 0, v3 = 0;
    size_t fb = 0, fe = 0;
    std::vector<Inst> ins;
    std::vector<Block> blks;
    std::vector<int> bidx;
    std::vector<uint8_t> bool_ty, fn_bool_ptr, fn_bool_var, const_true, const_false, tag, owner, drop_id;

    explicit Unloop(const std::vector<uint32_t>& words) : in(words) {}
    bool ok(uint32_t id) const { return id > 0 && id < bound; }
    int bi(uint32_t id) const { return ok(id) ? bidx[id] : -1; }
    bool is_flag(uint32_t id) const { return id == v1 || id == v2 || id == v3; }
    bool is_plain_branch(uint32_t blk, uint32_t dst) const {
        const Block& b = blks[bi(blk)];
        return b.end - b.beg == 2 && ins[b.beg + 1].op == OpBranch && ins[b.beg + 1].len == 2 && ins[b.beg + 1].w[1] == dst;
    }
    bool is_flag_load(size_t i, uint32_t& res, uint32_t& ptr) const {
        const auto [w, op, len] = ins[i];
        if (op != OpLoad || len < 4 || !plain_mem_op(w, len, 4) || !ok(w[1]) || !bool_ty[w[1]] || !ok(w[2]) || !ok(w[3]) ||
            !fn_bool_var[w[3]]) return false;
        res = w[2]; ptr = w[3];
        return true;
    }

    bool parse_module();
    bool match_skeleton();
    bool check_regions();
    uint8_t abstract_eval(uint32_t start, uint32_t stop, uint8_t init_mask, Region region) const;
    void emit(std::vector<uint32_t>& out) const;
};

bool Unloop::parse_module() {
    if (in.size() < 5 || in[0] != SpvMagic || !in[3] || in[3] > MaxBound || !decode(in, ins)) return false;
    bound = in[3];
    bool_ty.assign(bound, 0); fn_bool_ptr.assign(bound, 0); fn_bool_var.assign(bound, 0);
    const_true.assign(bound, 0); const_false.assign(bound, 0); bidx.assign(bound, -1);
    int fn_count = 0, end_count = 0, entry_count = 0;
    uint32_t entry_fn = 0;
    for (size_t i = 0; i < ins.size(); ++i) {
        const auto [w, op, len] = ins[i];
        if (op == OpFunction) { ++fn_count; fb = i; continue; }
        if (op == OpFunctionEnd) { ++end_count; fe = i; continue; }
        if (fn_count) continue;
        if (op == OpEntryPoint) { if (len < 4 || w[1] != ModelVertex || !ok(w[2])) return false; ++entry_count; entry_fn = w[2]; }
        else if (op == OpDecorationGroup || op == OpGroupDecorate || op == OpGroupMemberDecorate) return false;
        else if (((op == OpDecorate || op == OpDecorateId) && len >= 3 && w[2] == DecorationVolatile) ||
                 (op == OpMemberDecorate && len >= 4 && w[3] == DecorationVolatile)) return false;
        else if (op == OpTypeBool && len == 2 && ok(w[1])) bool_ty[w[1]] = 1;
        else if (op == OpTypePointer && len == 4 && w[2] == StorageFunction && ok(w[1]) && ok(w[3]) && bool_ty[w[3]]) fn_bool_ptr[w[1]] = 1;
        else if (op == OpConstantTrue && len == 3 && ok(w[1]) && ok(w[2]) && bool_ty[w[1]]) const_true[w[2]] = 1;
        else if (op == OpConstantFalse && len == 3 && ok(w[1]) && ok(w[2]) && bool_ty[w[1]]) const_false[w[2]] = 1;
    }
    if (fn_count != 1 || end_count != 1 || fb >= fe || fe + 1 != ins.size()) return false;
    if (ins[fb].len != 5 || !ok(ins[fb].w[2]) || ins[fe].len != 1 || entry_count != 1 || entry_fn != ins[fb].w[2]) return false;

    bool leading_vars = false;
    for (size_t i = fb + 1; i < fe; ++i) {
        const auto [w, op, len] = ins[i];
        if (is_forbidden_fn_op(op)) return false;
        if (op == OpLabel) {
            if (len != 2 || !ok(w[1]) || bidx[w[1]] >= 0) return false;
            if (!blks.empty()) blks.back().end = i;
            bidx[w[1]] = static_cast<int>(blks.size());
            blks.push_back({w[1], i, fe});
            leading_vars = (blks.size() == 1);
        } else if (blks.empty()) return false;
        else if (op == OpVariable) {
            if (!leading_vars) return false;
            if (len >= 4 && w[3] == StorageFunction && ok(w[1]) && ok(w[2]) && fn_bool_ptr[w[1]]) fn_bool_var[w[2]] = 1;
        } else if (op != OpLine) leading_vars = false;
    }
    if (blks.size() < 8) return false;
    struct Loop { uint32_t h, m, c; };
    std::vector<Loop> loops;
    for (const Block& b : blks) {
        if (b.end <= b.beg + 1) return false;
        for (size_t i = b.beg + 1; i < b.end; ++i) {
            const auto [w, op, len] = ins[i];
            if (op == OpLoopMerge) { if (len < 4 || i + 2 != b.end) return false; loops.push_back({b.id, w[1], w[2]}); }
            else if (op == OpSelectionMerge &&
                     (len != 3 || i + 2 != b.end || ins[b.end - 1].op != OpBranchConditional || ins[b.end - 1].len < 4 || bi(w[1]) < 0))
                return false;
        }
    }
    if (loops.size() != 2) return false;
    h1 = loops[0].h; m1 = loops[0].m; c1 = loops[0].c; h2 = loops[1].h; m2 = loops[1].m; c2 = loops[1].c;
    return bi(m1) >= 0 && bi(c1) >= 0 && bi(m2) >= 0 && bi(c2) >= 0;
}

bool Unloop::match_skeleton() {
    auto match_header = [&](uint32_t h, uint32_t& next) {
        const Block& b = blks[bi(h)];
        if (b.end - b.beg != 3 || ins[b.beg + 1].op != OpLoopMerge || ins[b.beg + 2].op != OpBranch || ins[b.beg + 2].len != 2) return false;
        next = ins[b.beg + 2].w[1];
        return bi(next) >= 0;
    };
    auto match_continue = [&](uint32_t cb, uint32_t h, uint32_t m, uint32_t& va, uint32_t& vb) {
        const Block& b = blks[bi(cb)];
        uint32_t r0 = 0, r1 = 0;
        if (b.end - b.beg != 5 || !is_flag_load(b.beg + 1, r0, va) || !is_flag_load(b.beg + 2, r1, vb)) return false;
        const auto [w2, op2, len2] = ins[b.beg + 3];
        const auto [w3, op3, len3] = ins[b.beg + 4];
        if (op2 != OpLogicalOr || len2 != 5 || !ok(w2[1]) || !bool_ty[w2[1]] || !ok(w2[2])) return false;
        if (!((w2[3] == r0 && w2[4] == r1) || (w2[3] == r1 && w2[4] == r0))) return false;
        return op3 == OpBranchConditional && len3 >= 4 && w3[1] == w2[2] && w3[2] == h && w3[3] == m;
    };
    uint32_t v1b = 0;
    if (!match_header(h1, b1) || !match_header(h2, b2) || !match_continue(c1, h1, m1, v1, v1b) || v1 != v1b) return false;
    if (!match_continue(c2, h2, m2, v2, v3) || v1 == v2 || v1 == v3 || v2 == v3) return false;

    const Block& bm1 = blks[bi(m1)], &bb1 = blks[bi(b1)], &bb2 = blks[bi(b2)];
    if (bm1.end - bm1.beg != 2 || ins[bm1.beg + 1].op != OpReturn || ins[bm1.beg + 1].len != 1) return false;
    if (bb1.end - bb1.beg < 3 || bb2.end - bb2.beg < 3 || ins[bb1.end - 2].op != OpSelectionMerge ||
        ins[bb2.end - 2].op != OpSelectionMerge) return false;
    sm1 = ins[bb1.end - 2].w[1]; cond1 = ins[bb1.end - 1].w[1]; t1 = ins[bb1.end - 1].w[2]; f1 = ins[bb1.end - 1].w[3];
    sm2 = ins[bb2.end - 2].w[1]; cond2 = ins[bb2.end - 1].w[1]; t2 = ins[bb2.end - 1].w[2]; f2 = ins[bb2.end - 1].w[3];
    if (!ok(cond1) || !ok(cond2) || bi(t1) < 0 || bi(f1) < 0 || bi(t2) < 0 || bi(f2) < 0 || !is_plain_branch(m2, sm1)) return false;

    auto match_not_v1 = [&](uint32_t blk, uint32_t& tt, uint32_t& ff) {
        const Block& b = blks[bi(blk)];
        uint32_t r0 = 0, ptr = 0;
        if (b.end - b.beg != 5 || !is_flag_load(b.beg + 1, r0, ptr) || ptr != v1) return false;
        const auto [w1, op1, len1] = ins[b.beg + 2];
        const auto [w2, op2, len2] = ins[b.beg + 3];
        const auto [w3, op3, len3] = ins[b.beg + 4];
        if (op1 != OpLogicalNot || len1 != 4 || !ok(w1[1]) || !bool_ty[w1[1]] || !ok(w1[2]) || w1[3] != r0) return false;
        if (op2 != OpSelectionMerge || len2 != 3 || op3 != OpBranchConditional || len3 < 4 || w3[1] != w1[2] || w2[1] != w3[3]) return false;
        tt = w3[2]; ff = w3[3];
        return bi(tt) >= 0 && bi(ff) >= 0;
    };
    if (!match_not_v1(f1, tf1, ff1) || !match_not_v1(f2, tf2, ff2) || tf2 == ff2) return false;
    if (ff1 != h2 && !is_plain_branch(ff1, h2)) return false;

    owner.assign(bound, 0);
    for (size_t k = 1; k <= 2; ++k) {
        const uint32_t id = ins[blks[bi(f1)].beg + k].w[2];
        if (owner[id]) return false;
        owner[id] = 3;
    }
    auto check_cond = [&](uint32_t blk, uint32_t cond_id, uint8_t req_mask, uint8_t owner_tag) {
        const Block& b = blks[bi(blk)];
        std::vector<uint8_t> load_flag(bound, 0), not_flag(bound, 0), seen(bound, 0);
        std::vector<std::pair<uint32_t, uint32_t>> and_ops(bound);
        for (size_t i = b.beg + 1; i < b.end - 2; ++i) {
            const auto [w, op, len] = ins[i];
            if (!is_pure_cond_op(op) || len < 3 || !ok(w[2]) || owner[w[2]]) return false;
            if (op == OpLoad && (len < 4 || !plain_mem_op(w, len, 4))) return false;
            owner[w[2]] = owner_tag;
            if (op == OpLoad && ok(w[1]) && bool_ty[w[1]]) load_flag[w[2]] = (w[3] == v1) ? 1 : (w[3] == v2 ? 2 : (w[3] == v3 ? 4 : 0));
            else if (op == OpLogicalNot && len == 4 && ok(w[1]) && bool_ty[w[1]] && ok(w[3])) not_flag[w[2]] = load_flag[w[3]];
            else if (op == OpLogicalAnd && len == 5 && ok(w[1]) && bool_ty[w[1]] && ok(w[3]) && ok(w[4])) and_ops[w[2]] = {w[3], w[4]};
        }
        uint8_t got = 0;
        for (std::vector<uint32_t> st = {cond_id}; !st.empty();) {
            const uint32_t x = st.back(); st.pop_back();
            if (!ok(x) || seen[x]) continue;
            seen[x] = 1; got |= not_flag[x];
            if (and_ops[x].first) { st.push_back(and_ops[x].first); st.push_back(and_ops[x].second); }
        }
        return (got & req_mask) == req_mask;
    };
    if (!check_cond(b1, cond1, 1, 1) || !check_cond(b2, cond2, 7, 2)) return false;

    // Flag addresses never escape: every use of v1, v2, v3 is a plain OpLoad or plain OpStore.
    for (const Block& b : blks)
        for (size_t i = b.beg + 1; i < b.end; ++i) {
            const auto [w, op, len] = ins[i];
            for (uint32_t k = 1; k < len; ++k) {
                if (is_literal(w, op, len, k) || (op == OpVariable && k == 2) || !is_flag(w[k])) continue;
                const bool plain_ld = op == OpLoad && k == 3 && len >= 4 && plain_mem_op(w, len, 4);
                const bool plain_st = op == OpStore && k == 1 && len >= 3 && plain_mem_op(w, len, 3);
                if (!plain_ld && !plain_st) return false;
            }
        }
    return true;
}

bool Unloop::check_regions() {
    tag.assign(blks.size(), Unvisited);
    std::vector<uint8_t> color(blks.size(), 0);
    auto set_tag = [&](uint32_t id, Region r) { const int x = bi(id); return x >= 0 && !tag[x] && ((tag[x] = r), true); };
    if (!set_tag(h1, KeptCtrl) || !set_tag(b1, KeptCtrl) || !set_tag(f1, KeptCtrl) || !set_tag(h2, KeptCtrl) || !set_tag(b2, KeptCtrl) ||
        !set_tag(f2, DropCtrl) || !set_tag(m2, DropCtrl) || !set_tag(m1, DropCtrl) || !set_tag(c2, DropCont2) || !set_tag(c1, DropCont1) ||
        (ff1 != h2 && !set_tag(ff1, KeptCtrl))) return false;

    // Partition regions and prove every region is a finite DAG via 3-color DFS.
    auto reach = [&](uint32_t start, uint32_t stop, Region region, bool allow_return) {
        if (stop && start == stop) return true;
        const int sidx = bi(start);
        if (sidx < 0 || (tag[sidx] && tag[sidx] != region) || color[sidx] == 1) return false;
        if (color[sidx] == 2) return true;
        tag[sidx] = region; color[sidx] = 1;
        for (std::vector<std::pair<int, int>> st = {{sidx, 0}}; !st.empty();) {
            const int u = st.back().first;
            int& step = st.back().second;
            const auto [w, op, len] = ins[blks[u].end - 1];
            uint32_t dst = 0;
            bool has_dst = false;
            if (op == OpBranch && len == 2) { if (!step++) { dst = w[1]; has_dst = true; } }
            else if (op == OpBranchConditional && len >= 4) { if (step < 2) { dst = w[2 + step++]; has_dst = true; } }
            else if (op != OpReturn || len != 1 || !allow_return) return false;
            if (!has_dst) { color[u] = 2; st.pop_back(); continue; }
            if (stop && dst == stop) continue;
            const int iv = bi(dst);
            if (iv < 0 || (tag[iv] && tag[iv] != region) || color[iv] == 1) return false;
            if (!color[iv]) { tag[iv] = region; color[iv] = 1; st.push_back({iv, 0}); }
        }
        return true;
    };
    if (!reach(blks[0].id, h1, Entry, false) || !reach(t1, sm1, Then1, false) || !reach(tf1, ff1, Else1Body, false) ||
        !reach(t2, sm2, Then2, false) || !reach(tf2, ff2, Else2Body, false) || !reach(ff2, 0, Tail, true) ||
        !reach(sm2, c2, DropCont2, false) || !reach(sm1, c1, DropCont1, false)) return false;

    drop_id.assign(bound, 0);
    for (size_t i = 0; i < blks.size(); ++i) {
        if (tag[i] == Unvisited) return false;
        const uint32_t bid = blks[i].id;
        if (tag[i] >= DropCtrl) drop_id[bid] = 1;
        for (size_t k = blks[i].beg + 1; k < blks[i].end; ++k) {
            const auto [w, op, len] = ins[k];
            if ((bid == tf2 || bid == ff2) && op == OpPhi) return false;
            if (tag[i] >= DropCtrl && (op == OpLoad || op == OpLogicalOr || op == OpLogicalAnd || op == OpLogicalNot) &&
                len >= 3 && ok(w[2])) drop_id[w[2]] = 1;
            if (tag[i] == DropCont2 || tag[i] == DropCont1) {
                uint32_t r = 0, p = 0;
                if (op == OpLoad) { if (!is_flag_load(k, r, p) || !is_flag(p)) return false; }
                else if (!(((op == OpLogicalOr || op == OpLogicalAnd) && len == 5) || (op == OpLogicalNot && len == 4) ||
                           op == OpSelectionMerge || op == OpBranch || op == OpBranchConditional)) return false;
            } else if (tag[i] == Tail && op == OpLoad && len >= 4 && is_flag(w[3])) return false;
        }
    }

    // Structured-CFG nesting and duplicate merge-target checks for surviving selections.
    for (size_t i = 0; i < blks.size(); ++i) {
        if (tag[i] >= DropCtrl || blks[i].end - blks[i].beg < 3 || ins[blks[i].end - 2].op != OpSelectionMerge) continue;
        const Block& b = blks[i];
        const uint32_t merge_id = ins[b.end - 2].w[1];
        if ((b.id != b1 && b.id != b2 && (merge_id == tf2 || merge_id == ff2)) || (b.id != f1 && merge_id == ff1)) return false;
        if (tag[i] != Then1 && tag[i] != Then2) continue;
        const uint8_t reg = tag[i];
        const uint32_t old_merge = (reg == Then1) ? sm1 : sm2;
        if (tag[bi(merge_id)] != reg) return false;
        std::vector<uint8_t> vis(blks.size(), 0);
        for (std::vector<uint32_t> st = {ins[b.end - 1].w[2], ins[b.end - 1].w[3]}; !st.empty();) {
            const uint32_t x = st.back(); st.pop_back();
            if (x == merge_id) continue;
            if (x == old_merge) return false;
            const int ix = bi(x);
            if (ix < 0 || tag[ix] != reg) return false;
            if (vis[ix]) continue;
            vis[ix] = 1;
            const auto [w, op, len] = ins[blks[ix].end - 1];
            if (op == OpBranch) st.push_back(w[1]);
            else if (op == OpBranchConditional) { st.push_back(w[2]); st.push_back(w[3]); }
        }
    }

    for (size_t i = 0; i < fb; ++i) {
        const auto [w, op, len] = ins[i];
        if ((op == OpMemberName || op == OpMemberDecorate || op == OpMemberDecorateString || op == OpExecutionModeId) &&
            len >= 2 && ok(w[1]) && drop_id[w[1]]) return false;
        if (op == OpDecorateId || op == OpExecutionModeId) {
            for (uint32_t j = 3; j < len; ++j) if (ok(w[j]) && drop_id[w[j]]) return false;
        } else if (op == OpExtInst) {
            for (uint32_t j = 1; j < len; ++j) if (j != 4 && ok(w[j]) && drop_id[w[j]]) return false;
        }
    }
    for (size_t i = 0; i < blks.size(); ++i) {
        if (tag[i] >= DropCtrl) continue;
        const uint32_t bid = blks[i].id;
        for (size_t k = blks[i].beg + 1; k < blks[i].end; ++k) {
            const auto [w, op, len] = ins[k];
            if (((bid == h1 || bid == h2) && op == OpLoopMerge) || ((bid == b1 || bid == b2) && op == OpSelectionMerge)) continue;
            for (uint32_t j = 1; j < len; ++j) {
                if (is_literal(w, op, len, j)) continue;
                if ((bid == b2 && op == OpBranchConditional && j == 3 && w[j] == f2) ||
                    (tag[i] == Then1 && is_branch_dst(op, j) && w[j] == sm1) ||
                    (tag[i] == Then2 && is_branch_dst(op, j) && w[j] == sm2) || !ok(w[j])) continue;
                if (drop_id[w[j]]) return false;
                if (owner[w[j]] && bid != (owner[w[j]] == 1 ? b1 : (owner[w[j]] == 2 ? b2 : f1))) return false;
            }
        }
    }
    return true;
}

// 3-bit abstract interpretation of (v1, v2, v3) across one region, returning reachable states at `stop`.
uint8_t Unloop::abstract_eval(uint32_t start, uint32_t stop, uint8_t init_mask, Region region) const {
    std::vector<uint8_t> reach_mask(blks.size(), 0);
    reach_mask[bi(start)] = init_mask;
    for (bool changed = true; changed;) {
        changed = false;
        for (size_t i = 0; i < blks.size(); ++i) {
            if (tag[i] != region || !reach_mask[i]) continue;
            uint8_t m = reach_mask[i];
            std::vector<std::pair<uint32_t, uint8_t>> ssa;
            for (size_t k = blks[i].beg + 1; k < blks[i].end; ++k) {
                const auto [w, op, len] = ins[k];
                uint32_t res = 0, ptr = 0;
                if (is_flag_load(k, res, ptr) && is_flag(ptr)) ssa.push_back({res, ptr == v1 ? uint8_t(0) : ptr == v2 ? uint8_t(2) : uint8_t(4)});
                else if (op == OpLogicalNot && len == 4 && ok(w[1]) && bool_ty[w[1]] && ok(w[2])) {
                    for (const auto& p : ssa) if (p.first == w[3]) { ssa.push_back({w[2], static_cast<uint8_t>(p.second ^ 1u)}); break; }
                } else if (op == OpStore && len >= 3 && is_flag(w[1])) {
                    const uint32_t vi = (w[1] == v1) ? 0u : (w[1] == v2 ? 1u : 2u), bit = 1u << vi;
                    const bool is_t = ok(w[2]) && const_true[w[2]], is_f = ok(w[2]) && const_false[w[2]];
                    uint8_t nm = 0;
                    for (uint32_t q = 0; q < 8; ++q)
                        if (m & bit8(q)) nm |= is_t ? bit8(q | bit) : is_f ? bit8(q & ~bit) : static_cast<uint8_t>(bit8(q & ~bit) | bit8(q | bit));
                    m = nm;
                    ssa.erase(std::remove_if(ssa.begin(), ssa.end(), [vi](const auto& p) { return (p.second >> 1) == vi; }), ssa.end());
                }
            }
            auto prop = [&](uint32_t dst, uint8_t dm) {
                const int di = bi(dst);
                if (dm && di >= 0 && (reach_mask[di] | dm) != reach_mask[di]) { reach_mask[di] |= dm; changed = true; }
            };
            const auto [w, op, len] = ins[blks[i].end - 1];
            if (op == OpBranch) prop(w[1], m);
            else if (op == OpBranchConditional) {
                int found = -1;
                for (const auto& p : ssa) if (p.first == w[1]) { found = p.second; break; }
                if (found >= 0) {
                    const uint32_t bit = 1u << (found >> 1), neg = found & 1u;
                    uint8_t mt = 0, mf = 0;
                    for (uint32_t q = 0; q < 8; ++q) if (m & bit8(q)) ((((q & bit) != 0 ? 1u : 0u) != neg) ? mt : mf) |= bit8(q);
                    prop(w[2], mt); prop(w[3], mf);
                } else { prop(w[2], m); prop(w[3], m); }
            }
        }
    }
    return reach_mask[bi(stop)];
}

void Unloop::emit(std::vector<uint32_t>& out) const {
    std::vector<uint32_t> res(in.begin(), in.begin() + 5);
    res.reserve(in.size());
    int cur_blk = -1;
    for (const auto [w, op, len] : ins) {
        if (op == OpLabel) cur_blk = bi(w[1]);
        else if (op == OpFunctionEnd) cur_blk = -1;
        if ((op == OpName || op == OpDecorate || op == OpDecorateId || op == OpDecorateString) && len >= 2 && ok(w[1]) && drop_id[w[1]])
            continue;
        if (cur_blk >= 0 && tag[cur_blk] >= DropCtrl) continue;
        const uint32_t bid = cur_blk >= 0 ? blks[cur_blk].id : 0u;
        if ((bid == h1 || bid == h2) && op == OpLoopMerge) continue;
        for (uint32_t j = 0; j < len; ++j) {
            uint32_t v = w[j];
            if (bid == b1 && op == OpSelectionMerge && j == 1) v = ff2;
            else if (bid == b2 && op == OpSelectionMerge && j == 1) v = tf2;
            else if (bid == b2 && op == OpBranchConditional && j == 3 && v == f2) v = tf2;
            else if (cur_blk >= 0 && tag[cur_blk] == Then1 && is_branch_dst(op, j) && v == sm1) v = ff2;
            else if (cur_blk >= 0 && tag[cur_blk] == Then2 && is_branch_dst(op, j) && v == sm2) v = tf2;
            res.push_back(v);
        }
    }
    out = std::move(res);
}

}  // namespace

bool spirv_unloop_two_stage(const std::vector<uint32_t>& in, std::vector<uint32_t>& out) {
    Unloop u(in);
    if (!u.parse_module() || !u.match_skeleton() || !u.check_regions()) return false;
    if (u.abstract_eval(u.blks[0].id, u.h1, 0xffu, Entry) != 0x01u) return false;
    const uint8_t ms1 = u.abstract_eval(u.t1, u.sm1, 0x01u, Then1);
    if (!ms1 || (ms1 & 0x55u) != 0) return false;
    if (u.abstract_eval(u.tf1, u.ff1, 0x01u, Else1Body) != 0x01u) return false;
    const uint8_t ms2 = u.abstract_eval(u.t2, u.sm2, 0x01u, Then2);
    if (!ms2 || (ms2 & ~0x54u) != 0) return false;
    u.emit(out);
    return true;
}

}  // namespace nxrt::nvn::be::gpu
