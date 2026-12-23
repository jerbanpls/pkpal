// SPDX-License-Identifier: GPL-3.0-or-later
// spirv_frag_unloop (declared in nvn_spirv_patch.h): loops that only steer which path runs next, as plain selections.
//
// The translator writes "maybe A or else B, then maybe C" as a loop around a local bool flag:
//
//   header: loop (merge exit, continue latch)         latch: back to header while flag
//     body: if (cond && !flag) once.. (may set flag)  -> join -> latch
//     else guard: if (!flag) main..
//          test:  if (flag) tail.. (clears flag)
//          done -> join -> latch
//
// The flag is false on entry. If `once` sets it, a second round runs, and all that round does is go to `tail`. So `once` can go on to `test`
// directly and nothing has to be repeated:
//
//   header -> body: if (cond && !flag) once.. else guard -> main..
//   test: if (flag) tail..
//   done -> join -> latch -> exit
//
// Every path runs for the same pixels as before and as often as before, so derivatives and side effects stay what they were.
//
// Proven before a loop is changed, otherwise it is left alone:
//  - the seven control blocks hold exactly what the sketch says; `once`, `main` and `tail` are separate, are left only through their end and
//    share no block with a loop already changed;
//  - the flag is a local bool, only loaded and stored; outside the loop it is only set to false, in the function's first block;
//  - `cond && !flag` is a chain of ANDs with !flag in it, so it is false in a second round;
//  - the flag is false after `main` and after `tail`, whatever way was taken through them;
//  - `body` has no side effect, and no value of it is used outside it, so nobody sees that it runs once only;
//  - no phi depends on an edge that changes, no value of a dropped instruction is used, and no selection or loop in `once` ends at `join`.
#include "nvn_spirv_graph.h"
#include "nvn_spirv_patch.h"

#include <cstdint>
#include <initializer_list>
#include <utility>
#include <vector>

namespace nxrt::nvn::be::gpu {
namespace {

using namespace spv;

enum Part : uint8_t { Outside, Once, Main, Tail, Header, Body, Guard, Test, Done, Join, Latch };   // from Header on: the control blocks
enum FlagValue : uint8_t { False = 1, True = 2, Unknown = 3 };                                     // a set of possible values

struct Loop {
    int header = -1, body = -1, guard = -1, test = -1, done = -1, join = -1, latch = -1, exit = -1;
    int once = -1, main = -1, tail = -1;      // the first block of each path
    uint32_t flag = 0;
    std::vector<uint8_t> part;                // by block
};

struct Unloop {
    const Words& in;
    std::vector<Inst> insts;
    Graph graph;
    uint32_t bound = 0, false_id = 0;
    std::vector<uint8_t> is_true, is_false, is_flag;   // by id; is_flag: a bool variable of the function
    std::vector<Loop> loops;
    std::vector<int> loop_of;                          // by block: the changed loop it belongs to, -1: none

    explicit Unloop(const Words& words) : in(words) {}

    bool valid(uint32_t id) const { return id > 0 && id < bound; }
    int block(uint32_t label) const { return valid(label) ? graph.block_of[label] : -1; }
    size_t size(int b) const { return graph.blocks[b].end - graph.blocks[b].beg; }
    const uint32_t* words(size_t inst) const { return &in[insts[inst].at]; }
    const uint32_t* words(int b, size_t k) const { return words(graph.blocks[b].beg + k); }   // instruction k of a block, 0: its label
    bool ends_with(int b, std::initializer_list<uint32_t> ops) const;
    bool holds(int b, std::initializer_list<uint32_t> ops) const { return size(b) == ops.size() + 1 && ends_with(b, ops); }
    bool only_branches_to(int b, int target) const { return holds(b, {OpBranch}) && block(words(b, 1)[1]) == target; }

    bool read_module();
    bool match(int header, Loop& l) const;
    bool match_test(Loop& l) const;
    bool body_false_when_set(const Loop& l) const;
    bool mark_path(Loop& l, int start, int stop, Part part) const;
    bool mark_parts(Loop& l) const;
    bool uses_allow(const Loop& l) const;
    uint8_t flag_after(const Loop& l, int start, int stop, FlagValue before, Part part) const;
    void find_loops();
    Words rewrite() const;
};

bool Unloop::ends_with(int b, std::initializer_list<uint32_t> ops) const {
    if (size(b) <= ops.size()) return false;
    size_t i = graph.blocks[b].end - ops.size();
    for (uint32_t op : ops) {
        const Inst& inst = insts[i++];
        if (inst.op != op) return false;
        switch (op) {
            case OpBranch: if (inst.len != 2) return false; break;
            case OpSelectionMerge: if (inst.len < 2) return false; break;
            case OpLoopMerge: case OpBranchConditional: if (inst.len < 4) return false; break;
            case OpLogicalOr: if (inst.len != 5) return false; break;
            default: if (inst.len != 4) return false; break;       // OpLoad without memory operands, OpLogicalNot
        }
    }
    return true;
}

bool Unloop::read_module() {
    if (in.size() < 5 || !in[3] || in[3] > MaxBound || !decode(in, insts)) return false;
    bound = in[3];
    is_true.assign(bound, 0);
    is_false.assign(bound, 0);
    is_flag.assign(bound, 0);
    std::vector<uint8_t> bool_type(bound, 0), bool_pointer(bound, 0);
    uint32_t entry = 0;
    size_t first = 0, last = 0;
    for (size_t i = 0; i < insts.size(); ++i) {
        const uint32_t* w = words(i);
        const auto [at, op, len] = insts[i];
        if (op == OpGroupDecorate) return false;
        if (op == OpEntryPoint && len >= 4 && w[1] == ModelFragment) entry = w[2];
        else if (op == OpTypeBool && len == 2 && valid(w[1])) bool_type[w[1]] = 1;
        else if (op == OpTypePointer && len == 4 && w[2] == StorageFunction && valid(w[1]) && valid(w[3])) bool_pointer[w[1]] = bool_type[w[3]];
        else if (op == OpConstantTrue && len == 3 && valid(w[2])) is_true[w[2]] = 1;
        else if (op == OpConstantFalse && len == 3 && valid(w[2])) {
            is_false[w[2]] = 1;
            if (!false_id) false_id = w[2];
        } else if (op == OpFunction && len == 5 && w[2] == entry) first = i;
        else if (op == OpFunctionEnd && first && !last) last = i;
        else if (op == OpVariable && len == 4 && first && !last && w[3] == StorageFunction && valid(w[1]) && valid(w[2]))
            is_flag[w[2]] = bool_pointer[w[1]];
    }
    if (!entry || !last || !false_id || !graph.build(in, insts, first, last)) return false;
    loop_of.assign(graph.blocks.size(), -1);
    return true;
}

// The control blocks of the sketch, from the header on.
bool Unloop::match(int header, Loop& l) const {
    if (!holds(header, {OpLoopMerge, OpBranch})) return false;
    l.header = header;
    l.exit = block(words(header, 1)[1]);
    l.latch = block(words(header, 1)[2]);
    l.body = block(words(header, 2)[1]);
    if (l.exit < 0 || l.latch < 0 || l.body < 0) return false;

    if (!holds(l.latch, {OpLoad, OpBranchConditional})) return false;
    const uint32_t *load = words(l.latch, 1), *branch = words(l.latch, 2);
    l.flag = load[3];
    if (!valid(l.flag) || !is_flag[l.flag] || branch[1] != load[2] || block(branch[2]) != l.header || block(branch[3]) != l.exit) return false;

    if (!ends_with(l.body, {OpSelectionMerge, OpBranchConditional})) return false;
    branch = words(l.body, size(l.body) - 1);
    l.join = block(words(l.body, size(l.body) - 2)[1]);
    l.once = block(branch[2]);
    l.guard = block(branch[3]);
    if (l.join < 0 || l.once < 0 || l.guard < 0 || !only_branches_to(l.join, l.latch)) return false;

    if (!holds(l.guard, {OpLoad, OpLogicalNot, OpSelectionMerge, OpBranchConditional})) return false;
    load = words(l.guard, 1);
    branch = words(l.guard, 4);
    const uint32_t* negated = words(l.guard, 2);
    l.test = block(words(l.guard, 3)[1]);
    l.main = block(branch[2]);
    if (load[3] != l.flag || negated[3] != load[2] || branch[1] != negated[2] || l.test < 0 || l.main < 0 || block(branch[3]) != l.test) return false;
    return match_test(l);
}

// test: if (flag) or if (flag || false)
bool Unloop::match_test(Loop& l) const {
    const bool with_or = holds(l.test, {OpLoad, OpLogicalOr, OpSelectionMerge, OpBranchConditional});
    if (!with_or && !holds(l.test, {OpLoad, OpSelectionMerge, OpBranchConditional})) return false;
    const uint32_t *load = words(l.test, 1), *branch = words(l.test, size(l.test) - 1);
    if (load[3] != l.flag) return false;
    uint32_t condition = load[2];
    if (with_or) {
        const uint32_t* either = words(l.test, 2);
        const auto is_const_false = [&](uint32_t id) { return valid(id) && is_false[id]; };
        if (!(is_const_false(either[3]) && either[4] == load[2]) && !(is_const_false(either[4]) && either[3] == load[2])) return false;
        condition = either[2];
    }
    l.done = block(words(l.test, size(l.test) - 2)[1]);
    l.tail = block(branch[2]);
    return branch[1] == condition && l.done >= 0 && l.tail >= 0 && block(branch[3]) == l.done && only_branches_to(l.done, l.join);
}

bool has_no_effect(const Inst& inst) {
    const auto in = [op = inst.op](uint32_t a, uint32_t b) { return op >= a && op <= b; };
    if (inst.op == OpLoad) return inst.len == 4;
    return in(OpAccessChain, OpPtrAccessChain) || in(OpVectorShuffle, OpCopyObject) || in(OpConvertFToU, OpFOrdGreaterThanEqual) ||
           in(OpShiftRightLogical, OpBitCount);
}

// The body has no side effect, and its condition is an AND with !flag somewhere in it.
bool Unloop::body_false_when_set(const Loop& l) const {
    std::vector<uint8_t> flag_value(bound, 0), not_flag(bound, 0);
    std::vector<std::pair<uint32_t, uint32_t>> both(bound);         // the operands of an AND
    const Graph::Block& body = graph.blocks[l.body];
    for (size_t i = body.beg + 1; i < body.end - 2; ++i) {
        const uint32_t* w = words(i);
        const auto [at, op, len] = insts[i];
        if (!has_no_effect(insts[i])) return false;
        if (len < 4 || !valid(w[2])) continue;
        if (op == OpLoad && w[3] == l.flag) flag_value[w[2]] = 1;
        else if (op == OpLogicalNot && len == 4 && valid(w[3]) && flag_value[w[3]]) not_flag[w[2]] = 1;
        else if (op == OpLogicalAnd && len == 5) both[w[2]] = {w[3], w[4]};
    }
    std::vector<uint32_t> work{words(body.end - 1)[1]};
    for (int steps = 0; !work.empty() && steps < 32; ++steps) {
        const uint32_t id = work.back();
        work.pop_back();
        if (!valid(id)) continue;
        if (not_flag[id]) return true;
        if (both[id].first) work.insert(work.end(), {both[id].first, both[id].second});
    }
    return false;
}

// Gives every block between start and stop to one path. False when the path leaves the function, or enters another part.
bool Unloop::mark_path(Loop& l, int start, int stop, Part part) const {
    std::vector<int> work{start};
    while (!work.empty()) {
        const int b = work.back();
        work.pop_back();
        if (b == stop || (b >= 0 && l.part[b] == part)) continue;
        if (b < 0 || l.part[b] != Outside) return false;
        l.part[b] = part;
        const uint32_t* branch = words(graph.blocks[b].end - 1);
        if (ends_with(b, {OpBranch})) work.push_back(block(branch[1]));
        else if (ends_with(b, {OpBranchConditional})) work.insert(work.end(), {block(branch[2]), block(branch[3])});
        else return false;
    }
    return true;
}

bool Unloop::mark_parts(Loop& l) const {
    l.part.assign(graph.blocks.size(), Outside);
    const std::pair<int, Part> control[] = {{l.header, Header}, {l.body, Body}, {l.guard, Guard}, {l.test, Test},
                                            {l.done, Done}, {l.join, Join}, {l.latch, Latch}};
    for (const auto& [b, part] : control) {
        if (l.part[b] != Outside) return false;
        l.part[b] = part;
    }
    if (l.once == l.join || !mark_path(l, l.once, l.join, Once) || !mark_path(l, l.main, l.test, Main) ||
        !mark_path(l, l.tail, l.done, Tail)) return false;
    for (size_t b = 0; b < l.part.size(); ++b)
        if (l.part[b] != Outside && loop_of[b] >= 0) return false;
    return true;
}

// Everything the function does with the flag, the body's values, the dropped values and the edges that change.
bool Unloop::uses_allow(const Loop& l) const {
    enum : uint8_t { OfBody = 1, Dropped = 2 };
    std::vector<uint8_t> value(bound, 0);
    const Graph::Block& body = graph.blocks[l.body];
    for (size_t i = body.beg + 1; i < body.end - 2; ++i)
        if (has_result(insts[i].op) && insts[i].len >= 3 && valid(words(i)[2])) value[words(i)[2]] = OfBody;
    for (uint32_t id : {words(l.guard, 1)[2], words(l.guard, 2)[2], words(l.latch, 1)[2]}) {
        if (!valid(id)) return false;
        value[id] |= Dropped;
    }
    const uint32_t join = graph.blocks[l.join].id;
    bool starts_false = false;
    for (int b = 0; b < int(graph.blocks.size()); ++b) {
        const uint8_t part = l.part[b];
        for (size_t i = graph.blocks[b].beg + 1; i < graph.blocks[b].end; ++i) {
            const uint32_t* w = words(i);
            const auto [at, op, len] = insts[i];
            if (op == OpVariable) continue;
            if (op == OpPhi && (part >= Header || b == l.exit)) return false;
            if (part == Once && ((op == OpSelectionMerge && len >= 2 && w[1] == join) ||
                                 (op == OpLoopMerge && len >= 3 && (w[1] == join || w[2] == join)))) return false;
            for (uint32_t k = 1; k < len; ++k) {
                if (!is_id(op, len, k) || !valid(w[k])) continue;
                if (w[k] == l.flag) {
                    const bool stored = op == OpStore && len == 3 && k == 1;
                    if (part != Outside) {
                        if (!stored && !(op == OpLoad && len == 4)) return false;
                    } else {
                        if (b != 0 || !stored || !valid(w[2]) || !is_false[w[2]]) return false;
                        starts_false = true;
                    }
                }
                if ((value[w[k]] & OfBody) && b != l.body) return false;
                if ((value[w[k]] & Dropped) && b != l.guard && b != l.latch) return false;
            }
        }
    }
    return starts_false;
}

// The values the flag can have at `stop`, over every way through one path.
uint8_t Unloop::flag_after(const Loop& l, int start, int stop, FlagValue before, Part part) const {
    std::vector<uint8_t> at_entry(graph.blocks.size(), 0);
    at_entry[start] = before;
    for (bool changed = true; changed;) {
        changed = false;
        for (size_t b = 0; b < graph.blocks.size(); ++b) {
            if (l.part[b] != part || !at_entry[b]) continue;
            uint8_t now = at_entry[b];
            for (size_t i = graph.blocks[b].beg + 1; i < graph.blocks[b].end; ++i) {
                const uint32_t* w = words(i);
                if (insts[i].op != OpStore || insts[i].len != 3 || w[1] != l.flag) continue;
                now = !valid(w[2]) ? Unknown : is_false[w[2]] ? False : is_true[w[2]] ? True : Unknown;
            }
            for (int s : graph.blocks[b].succs) {
                if ((at_entry[s] | now) == at_entry[s]) continue;
                at_entry[s] |= now;
                changed = true;
            }
        }
    }
    return at_entry[stop];
}

void Unloop::find_loops() {
    for (int b = 0; b < int(graph.blocks.size()); ++b) {
        Loop l;
        if (!match(b, l) || !body_false_when_set(l) || !mark_parts(l) || !uses_allow(l) ||
            flag_after(l, l.main, l.test, False, Main) != False || flag_after(l, l.tail, l.done, True, Tail) != False) continue;
        for (size_t k = 0; k < l.part.size(); ++k)
            if (l.part[k] != Outside) loop_of[k] = int(loops.size());
        loops.push_back(std::move(l));
    }
}

Words Unloop::rewrite() const {
    std::vector<uint8_t> dropped(bound, 0);
    for (const Loop& l : loops)
        for (uint32_t id : {words(l.guard, 1)[2], words(l.guard, 2)[2], words(l.latch, 1)[2]}) dropped[id] = 1;
    const auto label = [&](int b) { return graph.blocks[b].id; };

    Words out(in.begin(), in.begin() + 5);
    out.reserve(in.size() + loops.size() * 4);
    int b = -1;
    for (size_t i = 0; i < insts.size(); ++i) {
        const uint32_t* w = words(i);
        const auto [at, op, len] = insts[i];
        if (op == OpLabel && len == 2) b = block(w[1]);
        else if (op == OpFunctionEnd) b = -1;
        if ((op == OpName || op == OpDecorate) && len >= 3 && valid(w[1]) && dropped[w[1]]) continue;
        const Loop* l = b >= 0 && loop_of[b] >= 0 ? &loops[loop_of[b]] : nullptr;
        const uint8_t part = l ? l->part[b] : uint8_t(Outside);
        if (part == Header && op == OpLoopMerge) continue;
        if ((part == Guard || part == Latch) && op != OpLabel) continue;
        const size_t copy = out.size();
        out.insert(out.end(), w, w + len);
        if (part == Guard) out.insert(out.end(), {head(OpBranch, 2), label(l->main)});
        // The flag is false here on every way: the store only says so, for a compiler that does not follow the paths.
        else if (part == Latch) out.insert(out.end(), {head(OpStore, 3), l->flag, false_id, head(OpBranch, 2), label(l->exit)});
        else if (part == Body && op == OpSelectionMerge) out[copy + 1] = label(l->test);
        else if (part == Once && (op == OpBranch || op == OpBranchConditional))
            for (uint32_t k = op == OpBranch ? 1 : 2; k <= (op == OpBranch ? 1u : 3u); ++k)
                if (w[k] == label(l->join)) out[copy + k] = label(l->test);
    }
    return out;
}

}  // namespace

bool spirv_frag_unloop(const std::vector<uint32_t>& in, std::vector<uint32_t>& out) {
    Unloop pass(in);
    if (!pass.read_module()) return false;
    pass.find_loops();
    if (pass.loops.empty()) return false;
    out = pass.rewrite();
    return true;
}

}  // namespace nxrt::nvn::be::gpu
