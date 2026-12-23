// SPDX-License-Identifier: GPL-3.0-or-later
// shadow::drop_repeated_min (declared in nvn_spirv_frag_module.h): a minimum that cannot change its operand any more.
//
// A lighting shader starts from a shadow term of its own (the base) and takes the minimum with it again after every light:
//     a = min(base, s0);  b = min(a, s1);  c = min(base, b)      ->      c = b
// b is already at most base, so c is b. The base and the running value live in local variables and cross branches and loops.
//
// What is proven before a minimum goes:
//   - the base is a local float variable with one store, outside every loop, that comes before each load counted as the base;
//   - the other operand is at most the base on every path: it is a minimum that had the base, or a value at most the base, as an operand, or
//     a copy, selection, phi or local variable that only such values reach. The facts are a fixed point over the whole function.
// A value with RelaxedPrecision proves nothing: it may be rounded up past the base.
//
// With one operand NaN, GLSL.std.450 leaves the result of FMin open; where it is the other operand (IEEE minNum), the value stays the same.
#include "nvn_spirv_frag_module.h"

#include <algorithm>

namespace nxrt::nvn::be::gpu::shadow {
using namespace spv;
namespace {

constexpr int MaxRounds = 64;
using Bits = std::vector<uint64_t>;                  // one bit per tracked variable: its value is at most the base

struct RepeatedMin {
    const Module& m;
    std::unordered_map<uint32_t, size_t> index;      // local float variable -> its bit
    uint32_t base = 0;
    std::vector<uint8_t> at_most;                    // per id: at most the base
    std::map<size_t, uint32_t> same_as;              // a minimum to take out -> the operand it equals

    explicit RepeatedMin(const Module& module) : m(module) {
        for (const auto& [var, local] : m.locals)
            if (local.type == m.float_type) index.emplace(var, index.size());
    }

    bool is_min(size_t i) const { return m.is_glsl(i, GlslFMin, 2) && m.words(i)[1] == m.float_type && !m.id(m.words(i)[2]).loose; }
    bool proven(uint32_t x) const { return x < m.bound && at_most[x]; }
    std::vector<uint32_t> bases() const;
    bool loads_base(uint32_t x) const;
    bool value_fact(size_t i, const Bits& vars) const;
    bool settle();
    void collect();
};

// Locals that can be a base and are an operand of two minimums or more.
std::vector<uint32_t> RepeatedMin::bases() const {
    std::map<uint32_t, int> mins;
    for (const Graph::Block& block : m.graph.blocks) {
        for (size_t i = block.beg + 1; i < block.end; ++i) {
            if (!is_min(i)) continue;
            for (uint32_t x : {m.words(i)[5], m.words(i)[6]}) {
                const uint32_t var = m.op(x) == OpLoad ? m.def(x)[3] : 0;
                const Local* local = m.local(var);
                if (local && index.count(var) && local->stores.size() == 1 && !m.graph.loop_depth[local->stores[0].block]) ++mins[var];
            }
        }
    }
    std::vector<uint32_t> out;
    for (const auto& [var, count] : mins)
        if (count >= 2) out.push_back(var);
    return out;
}

bool RepeatedMin::loads_base(uint32_t x) const {
    if (m.op(x) != OpLoad || m.def(x)[3] != base) return false;
    const Site store = m.local(base)->stores[0];
    const Id& load = m.id(x);
    return load.block == store.block ? load.inst > store.inst : m.graph.dominates(store.block, load.block);
}

bool RepeatedMin::value_fact(size_t i, const Bits& vars) const {
    const uint32_t* w = m.words(i);
    if (m.id(w[2]).loose) return false;
    switch (m.insts[i].op) {
        case OpLoad: {
            const auto it = index.find(w[3]);
            return it != index.end() && ((vars[it->second / 64] >> (it->second % 64)) & 1);
        }
        case OpExtInst: return is_min(i) && (loads_base(w[5]) || loads_base(w[6]) || proven(w[5]) || proven(w[6]));
        case OpSelect: return proven(w[4]) && proven(w[5]);
        case OpCopyObject: return proven(w[3]);
        case OpPhi:
            for (uint32_t k = 3; k < m.insts[i].len; k += 2)
                if (!proven(w[k])) return false;
            return m.insts[i].len > 3;
        default: return false;
    }
}

// Fills at_most. False when the facts still move after MaxRounds: then they prove nothing.
bool RepeatedMin::settle() {
    at_most.assign(m.bound, 0);
    std::vector<Bits> leaving(m.graph.blocks.size());   // the variables at a block's end; empty: not visited yet
    for (int round = 0; round < MaxRounds; ++round) {
        bool changed = false;
        for (int b : m.graph.order) {
            Bits vars((index.size() + 63) / 64, b ? ~0ull : 0ull);
            if (b)
                for (int p : m.graph.blocks[b].preds)
                    for (size_t k = 0; k < leaving[p].size(); ++k) vars[k] &= leaving[p][k];
            for (size_t i = m.graph.blocks[b].beg + 1; i < m.graph.blocks[b].end; ++i) {
                const uint32_t* w = m.words(i);
                if (m.insts[i].op == OpStore) {
                    const auto it = index.find(w[1]);
                    if (it == index.end()) continue;
                    const uint64_t bit = 1ull << (it->second % 64);
                    uint64_t& word = vars[it->second / 64];
                    word = proven(w[2]) ? word | bit : word & ~bit;
                } else if (has_result(m.insts[i].op)) {
                    const uint8_t fact = value_fact(i, vars);
                    changed |= at_most[w[2]] != fact;
                    at_most[w[2]] = fact;
                }
            }
            if (leaving[b] != vars) {
                leaving[b] = std::move(vars);
                changed = true;
            }
        }
        if (!changed) return true;
    }
    return false;
}

void RepeatedMin::collect() {
    for (int b : m.graph.order) {
        for (size_t i = m.graph.blocks[b].beg + 1; i < m.graph.blocks[b].end; ++i) {
            if (!is_min(i)) continue;
            const uint32_t x = m.words(i)[5], y = m.words(i)[6];
            if (loads_base(x) && proven(y)) same_as.try_emplace(i, y);
            else if (loads_base(y) && proven(x)) same_as.try_emplace(i, x);
        }
    }
}

}  // namespace

bool drop_repeated_min(const Words& in, Words& out) {
    Module m(in);
    if (!m.parse(true) || !m.glsl) return false;
    RepeatedMin mins(m);
    for (uint32_t base : mins.bases()) {
        mins.base = base;
        if (mins.settle()) mins.collect();
    }
    if (mins.same_as.empty()) return false;

    Edit edit(m);
    std::unordered_map<uint32_t, uint32_t> unused;   // uses that go with the minimums
    for (const auto& [i, kept] : mins.same_as) {
        const uint32_t* w = m.words(i);
        edit.before[i] = {head(OpCopyObject, 4), w[1], w[2], kept};
        edit.gone[i] = 1;
        ++unused[kept == w[5] ? w[6] : w[5]];
    }
    for (const Graph::Block& block : m.graph.blocks) {
        for (size_t i = block.beg + 1; i < block.end; ++i) {
            if (m.insts[i].op != OpLoad || !mins.index.count(m.words(i)[3])) continue;
            const uint32_t x = m.words(i)[2];
            const auto it = unused.find(x);
            if (m.id(x).uses == (it == unused.end() ? 0 : it->second)) edit.drop(i);
        }
    }
    out = edit.finish();
    return true;
}

}  // namespace nxrt::nvn::be::gpu::shadow
