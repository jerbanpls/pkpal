// SPDX-License-Identifier: GPL-3.0-or-later
// spirv_frag_ubo_groups (declaration and contract in nvn_spirv_patch.h): the words of one vec4 of a uniform block read with one load.
//
// An array element is read word by word, each at its own byte offset b = (element << n) + constant, as data[b >> 4][(b >> 2) & 3]:
//
//   x = block.data[((e << 6) + 16) >> 4][(((e << 6) + 16) >> 2) & 3]            v = block.data[(e << 2) + 1]
//   y = block.data[((e << 6) + 20) >> 4][(((e << 6) + 20) >> 2) & 3]     ->     x = v.x
//                                                                               y = v.y
//
// A mobile compiler that cannot prove the component constant loads the vec4 and selects at run time, once for each word. A word that stays
// alone keeps its scalar load and gets the constant component and the simpler vec4 index.
//
// What is proven, per 32-bit value: bits known to be 0 or 1 (Known), and the value as (base + add) >> shift, where base has its low 4 bits
// clear and add is a multiple of 4 (Origin). 32-bit wrap-around does not matter there: base gives no carry from the low 4 bits. Beyond that:
//  - reads become one load only inside one block and when nothing but plain loads uses their chains; a uniform block does not change while the
//    shader runs, so reading a word earlier gives the same value;
//  - (e << n) + add loses its shifts only when the largest e it can have does not overflow;
//  - an operation that may run at reduced precision proves nothing.
// Two rules are about cost only: reads are not joined for two words that are not neighbours, or when a block this one dominates reads words
// of that vec4 that are not read here.
#include "nvn_spirv_patch.h"

#include "nvn_spirv_graph.h"

#include <algorithm>
#include <bit>
#include <map>
#include <set>
#include <tuple>
#include <utility>
#include <vector>

namespace nxrt::nvn::be::gpu {
namespace {
using namespace spv;

struct Origin { uint32_t base = 0, add = 0, shift = 0; };         // (base + add) >> shift; base 0: nothing known
struct Value { Known bits; Origin from; };

enum : uint32_t {
    OpDecorateId = 332, OpDecorateString = 5632, DecorationRelaxedPrecision = 0, DecorationBlock = 2, DecorationVolatile = 21,
    DecorationCoherent = 23, DecorationNonUniform = 5300, GlslUMin = 38, GlslSMin = 39,
};

struct BlockReads {
    static constexpr size_t nowhere = ~size_t{0};

    struct Id {
        bool int32 = false, float32 = false;            // the id is a 32-bit integer / float type
        bool constant = false;                          // a 32-bit integer constant
        bool relaxed = false, special = false;          // decorated: RelaxedPrecision; volatile, coherent, non-uniform or through a group
        bool local = false;                             // a 32-bit integer local variable that is only loaded and stored whole
        uint32_t type = 0, value = 0;                   // a value's type; a constant's value
        uint32_t vec4 = 0, word = 0;                    // a uniform block struct { vec4 data[]; }: the types of a vec4 and of its components
        size_t def = nowhere;                           // the instruction in the main function that defines the id, and its block
        int block = -1;
        int stores = 0, store_block = -1;               // of a local variable: how many, and the block of the last one
    };

    const Words& in;
    std::vector<Inst> insts;
    std::vector<Id> ids;
    std::map<uint32_t, std::pair<uint32_t, uint32_t>> pointers;         // pointer type -> (storage class, pointee)
    std::map<uint32_t, uint32_t> uniform_ptr;                           // pointee -> Uniform pointer type
    std::map<std::pair<uint32_t, uint32_t>, uint32_t> const_id;         // (type, value) -> 32-bit integer constant
    std::map<uint32_t, std::vector<size_t>> loads;                      // chain to a word of a block -> its loads; only chains with no use
                                                                        // but plain loads in their own block
    uint32_t glsl = 0, bool_type = 0, uint_type = 0;
    size_t first_fn = 0, main_beg = 0, main_end = 0;
    Graph graph;

    explicit BlockReads(const Words& words) : in(words) {}
    const uint32_t* words(size_t i) const { return &in[insts[i].at]; }
    bool valid(uint32_t id) const { return id > 0 && id < ids.size(); }
    bool is_int(uint32_t id) const { return ids[ids[id].type].int32; }
    bool is_const(uint32_t id, uint32_t value) const { return ids[id].constant && ids[id].value == value; }
    static bool is_chain(const Inst& i) { return (i.op == OpAccessChain || i.op == OpInBoundsAccessChain) && i.len == 7; }

    // Types, constants and uniform blocks. False: not a fragment module.
    bool declarations() {
        if (in.size() < 5 || !in[3] || in[3] > MaxBound || !decode(in, insts)) return false;
        ids.resize(in[3]);
        std::map<uint32_t, uint32_t> vec4, array, member0;              // type -> type of an element / of the first member
        std::set<uint32_t> block, offset0, stride16;
        uint32_t entry = 0;
        for (; first_fn < insts.size() && insts[first_fn].op != OpFunction; ++first_fn) {
            const uint32_t* w = words(first_fn);
            const uint32_t op = insts[first_fn].op, len = insts[first_fn].len;
            if (op == OpEntryPoint && len >= 4 && w[1] == ModelFragment) entry = w[2];
            if (len < 2 || !valid(w[1])) continue;
            if (op == OpExtInstImport && len >= 5 && std::equal(w + 2, w + 5, GlslName)) glsl = w[1];
            else if (op == OpGroupDecorate) {
                for (uint32_t k = 2; k < len; ++k)
                    if (valid(w[k])) ids[w[k]].special = true;
            } else if (op == OpDecorate && len >= 3) {
                Id& id = ids[w[1]];
                if (w[2] == DecorationRelaxedPrecision) id.relaxed = true;
                else if (w[2] == DecorationBlock) block.insert(w[1]);
                else if (w[2] == DecorationVolatile || w[2] == DecorationCoherent || w[2] == DecorationNonUniform) id.special = true;
                else if (w[2] == DecorationArrayStride && len >= 4 && w[3] == 16) stride16.insert(w[1]);
            } else if (op == OpMemberDecorate && len >= 5 && w[2] == 0 && w[3] == DecorationOffset && w[4] == 0) offset0.insert(w[1]);
            else if (op == OpTypeBool) bool_type = w[1];
            else if (op == OpTypeInt && len == 4 && w[2] == 32) {
                ids[w[1]].int32 = true;
                if (!w[3] && !uint_type) uint_type = w[1];
            } else if (op == OpTypeFloat && len >= 3 && w[2] == 32) ids[w[1]].float32 = true;
            else if (op == OpTypeVector && len == 4 && w[3] == 4) vec4[w[1]] = w[2];
            else if (op == OpTypeArray && len == 4) array[w[1]] = w[2];
            else if (op == OpTypeStruct && len >= 3) member0[w[1]] = w[2];
            else if (op == OpTypePointer && len == 4) {
                pointers[w[1]] = {w[2], w[3]};
                if (w[2] == StorageUniform) uniform_ptr[w[3]] = w[1];
            } else if (op == OpConstant && len == 4 && valid(w[2]) && ids[w[1]].int32) {
                ids[w[2]].constant = true;
                ids[w[2]].type = w[1];
                ids[w[2]].value = w[3];
                const_id[{w[1], w[3]}] = w[2];
            } else if (op == OpVariable && len >= 4 && valid(w[2]) && w[3] == StorageUniform && !ids[w[2]].special) {
                const uint32_t type = pointers[w[1]].second, data = member0[type], element = array[data], word = vec4[element];
                if (block.count(type) && offset0.count(type) && stride16.count(data) && valid(word) && (ids[word].int32 || ids[word].float32)) {
                    ids[w[2]].vec4 = element;
                    ids[w[2]].word = word;
                }
            }
        }
        for (size_t i = first_fn; entry && i < insts.size() && !main_end; ++i) {
            if (insts[i].op == OpFunction && insts[i].len == 5 && words(i)[2] == entry) main_beg = i;
            else if (insts[i].op == OpFunctionEnd && main_beg) main_end = i;
        }
        return main_end != 0;
    }

    // The main function: its blocks, where each value is defined, and how the local variables and the chains are used. False: malformed.
    bool body(bool loops) {
        for (size_t i = main_beg; i < main_end; ++i) {                  // from here on every id of the function is a safe index
            const uint32_t* w = words(i);
            const uint32_t op = insts[i].op, len = insts[i].len;
            if (has_result(op) && (len < 3 || !valid(w[1]) || !valid(w[2]))) return false;
            for (uint32_t k = 1; k < len; ++k)
                if (is_id(op, len, k) && w[k] >= ids.size()) return false;
        }
        if (!graph.build(in, insts, main_beg, main_end, loops)) return false;
        for_each_instruction([&](int b, size_t i) {
            const uint32_t* w = words(i);
            if (insts[i].op == OpVariable) {
                const auto p = pointers.find(w[1]);
                ids[w[2]].local = insts[i].len == 4 && w[3] == StorageFunction && !ids[w[2]].special && p != pointers.end() &&
                                  p->second.first == StorageFunction && valid(p->second.second) && ids[p->second.second].int32;
            } else if (has_result(insts[i].op)) {
                ids[w[2]].type = w[1];
                ids[w[2]].def = i;
                ids[w[2]].block = b;
                if (is_chain(insts[i]) && ids[w[3]].vec4 && !ids[w[2]].special) loads[w[2]];
            }
        });
        for_each_instruction([&](int b, size_t i) {
            const uint32_t* w = words(i);
            const uint32_t op = insts[i].op, len = insts[i].len;
            if (op == OpVariable) return;
            for (uint32_t k = 1; k < len; ++k) {
                if (!is_id(op, len, k)) continue;
                Id& id = ids[w[k]];
                const bool plain_load = op == OpLoad && len == 4;
                if (id.local && op == OpStore && len == 3 && k == 1) {
                    ++id.stores;
                    id.store_block = b;
                } else if (!plain_load) id.local = false;
                const auto chain = loads.find(w[k]);
                if (chain == loads.end() || (id.def == i && k == 2)) continue;
                if (plain_load && id.block == b && w[1] == ids[words(id.def)[3]].word) chain->second.push_back(i);
                else loads.erase(chain);
            }
        });
        return true;
    }

    // Value `id` can be used in block b right before instruction `at`.
    bool available(uint32_t id, int b, size_t at) const {
        return graph.dominates(ids[id].block, b) && (ids[id].block != b || ids[id].def < at);
    }

  private:
    static constexpr uint32_t GlslName[3] = {0x4c534c47u, 0x6474732eu, 0x3035342eu};   // "GLSL.std.450"

    template <class Visit> void for_each_instruction(Visit visit) {
        for (size_t b = 0; b < graph.blocks.size(); ++b)
            for (size_t i = graph.blocks[b].beg + 1; i < graph.blocks[b].end; ++i) visit(int(b), i);
    }
};

// Visits the main function's reachable instructions, definitions before uses, and keeps value[id] up to date through integer copies and local
// variables. A load gets what was stored last in its own block, or by the variable's only store when that store's block dominates it: the
// stored value's own operands cannot have been computed again in between without the store running again too.
// Everything else goes to visit(block, instruction), which fills in value[] for the results it understands.
template <class Visit> void follow_values(const BlockReads& m, std::vector<Value>& value, Visit visit) {
    std::map<uint32_t, Value> here, only;               // local variable -> what this block stored last / what its only store stored
    for (const int b : m.graph.order) {
        here.clear();
        for (size_t i = m.graph.blocks[b].beg + 1; i < m.graph.blocks[b].end; ++i) {
            const uint32_t* w = m.words(i);
            const uint32_t op = m.insts[i].op, len = m.insts[i].len;
            if (op == OpFunctionCall) here.clear();
            else if (op == OpStore && len == 3 && m.ids[w[1]].local) {
                here[w[1]] = value[w[2]];
                if (m.ids[w[1]].stores == 1) only[w[1]] = value[w[2]];
            } else if (op == OpLoad && len >= 4 && m.ids[w[3]].local) {
                const BlockReads::Id& var = m.ids[w[3]];
                if (const auto v = here.find(w[3]); v != here.end()) value[w[2]] = v->second;
                else if (var.stores == 1 && var.store_block != b && m.graph.dominates(var.store_block, b)) value[w[2]] = only[w[3]];
            } else if ((op == OpBitcast || op == OpCopyObject) && len == 4 && m.is_int(w[2]) && m.is_int(w[3])) value[w[2]] = value[w[3]];
            else visit(b, i);
        }
    }
}

// The changes to a module: new constants and types, words before or in place of an instruction, and chains that go with their names.
struct Edit {
    BlockReads& m;
    uint32_t bound;
    Words decls;
    std::map<size_t, Words> before, replace;
    std::set<uint32_t> gone;

    explicit Edit(BlockReads& module) : m(module), bound(module.in[3]) {}

    uint32_t constant(uint32_t type, uint32_t value) {
        uint32_t& id = m.const_id[{type, value}];
        if (!id) {
            id = bound++;
            decls.insert(decls.end(), {head(OpConstant, 4), type, id, value});
        }
        return id;
    }

    void write(Words& out) const {
        out.assign(m.in.begin(), m.in.begin() + 5);
        out[3] = bound;
        out.reserve(m.in.size() + decls.size() + 64 * (before.size() + replace.size()));
        const auto append = [&](const Words& words) { out.insert(out.end(), words.begin(), words.end()); };
        for (size_t i = 0; i < m.insts.size(); ++i) {
            const uint32_t* w = m.words(i);
            const uint32_t op = m.insts[i].op, len = m.insts[i].len;
            if (i == m.first_fn) append(decls);
            const bool about = op == OpName || op == OpDecorate || op == OpDecorateId || op == OpDecorateString;
            if (about && len >= 2 && gone.count(w[1])) continue;
            if (BlockReads::is_chain(m.insts[i]) && gone.count(w[2])) continue;
            if (const auto b = before.find(i); b != before.end()) append(b->second);
            if (const auto r = replace.find(i); r != replace.end()) append(r->second);
            else out.insert(out.end(), w, w + len);
        }
    }
};

struct Read {
    size_t chain;                                       // instruction
    uint32_t comp;
    bool computed;                                      // the module computes the component, though it is always the same
};

struct Group {                                          // reads of one vec4 in one block, in order
    std::vector<Read> reads;
    uint32_t comps = 0;                                 // bit mask
    size_t first_load = BlockReads::nowhere;
};

struct UboGroups {
    using Key = std::tuple<int, uint32_t, uint32_t, uint32_t>;   // block, uniform block, base, byte offset of the vec4 from it

    BlockReads m;
    std::vector<Value> value;
    std::map<Key, Group> groups;
    std::vector<Read> single;                           // a computed component, and a vec4 index nothing is known about

    bool find();
    void evaluate(size_t i);
    void match(int block, size_t i);
    bool joins(const Key& key, const Group& group) const;
    uint32_t vec4_index(Edit& edit, const Key& key, size_t at) const;
    void join(Edit& edit, const Key& key, const Group& group);
    void name_component(Edit& edit, const Read& read, uint32_t index) const;
    bool rewrite(Words& out);
};

bool UboGroups::find() {
    if (!m.declarations() || !m.body(false)) return false;
    value.resize(m.ids.size());
    for (uint32_t id = 1; id < value.size(); ++id)
        if (m.ids[id].constant) value[id].bits = {~m.ids[id].value, m.ids[id].value};
    follow_values(m, value, [&](int block, size_t i) {
        if (BlockReads::is_chain(m.insts[i])) match(block, i);
        else evaluate(i);
    });
    return !groups.empty() || !single.empty();
}

void UboGroups::evaluate(size_t i) {
    const uint32_t* w = m.words(i);
    const uint32_t op = m.insts[i].op, len = m.insts[i].len;
    if (!has_result(op) || !m.is_int(w[2]) || m.ids[w[2]].relaxed) return;
    Value& r = value[w[2]];
    if (op == OpExtInst && len == 7 && w[3] == m.glsl && (w[4] == GlslUMin || w[4] == GlslSMin)) {
        const bool second = m.ids[w[6]].constant;
        if (!second && !m.ids[w[5]].constant) return;
        const uint32_t c = m.ids[second ? w[6] : w[5]].value, max = ~value[second ? w[5] : w[6]].bits.zero;
        if (w[4] == GlslSMin && ((c | max) >> 31)) return;         // a signed minimum is an unsigned one only without negative operands
        const uint32_t limit = std::min(max, c);
        r.bits.zero = limit ? ~(~0u >> std::countl_zero(limit)) : ~0u;
        return;
    }
    if (len != 5) return;
    const Value a = value[w[3]], b = value[w[4]];
    const bool by_const = m.ids[w[4]].constant;
    const uint32_t c = m.ids[w[4]].value;
    if (op == OpBitwiseAnd) r.bits = {a.bits.zero | b.bits.zero, a.bits.one & b.bits.one};
    else if (op == OpBitwiseOr) r.bits = {a.bits.zero & b.bits.zero, a.bits.one | b.bits.one};
    else if (op == OpBitwiseXor) {
        r.bits = {(a.bits.zero & b.bits.zero) | (a.bits.one & b.bits.one), (a.bits.zero & b.bits.one) | (a.bits.one & b.bits.zero)};
    } else if (op == OpShiftLeftLogical && by_const && c < 32) {
        r.bits = {(a.bits.zero << c) | ((1u << c) - 1), a.bits.one << c};
        if (c >= 4) r.from = {w[2], 0, 0};
    } else if (op == OpShiftRightLogical && by_const && c < 32) {
        r.bits = {(a.bits.zero >> c) | ~(~0u >> c), a.bits.one >> c};
        if (a.from.base && (c == 2 || c == 4) && a.from.shift + c <= 4) r.from = {a.from.base, a.from.add, a.from.shift + c};
    } else if (op == OpIAdd && (by_const || m.ids[w[3]].constant)) {
        const uint32_t x = by_const ? w[3] : w[4], add = by_const ? c : m.ids[w[3]].value;
        const Value& v = by_const ? a : b;
        r.bits = add_constant(v.bits, add);
        if (add & 3) return;
        if (v.from.base && !v.from.shift) r.from = {v.from.base, v.from.add + add, 0};
        else if ((v.bits.zero & 15) == 15 && m.is_int(x) && m.ids[x].block >= 0) r.from = {x, add, 0};
    }
}

void UboGroups::match(int block, size_t i) {
    const uint32_t* w = m.words(i);
    const auto& ubo = m.ids[w[3]];
    const auto pointer = m.pointers.find(w[1]);
    if (!ubo.vec4 || pointer == m.pointers.end() || pointer->second != std::pair<uint32_t, uint32_t>(StorageUniform, ubo.word)) return;
    if (!m.is_const(w[4], 0) || !m.is_int(w[6])) return;
    const Known comp = value[w[6]].bits;
    if ((comp.zero | comp.one) != ~0u || comp.one > 3) return;
    const Read read{i, comp.one, !m.ids[w[6]].constant};
    const Origin vec4 = value[w[5]].from;
    const auto loads = m.loads.find(w[2]);
    if (vec4.base && vec4.shift == 4 && m.graph.dominates(m.ids[vec4.base].block, block) && loads != m.loads.end() && !loads->second.empty()) {
        Group& g = groups[{block, w[3], vec4.base, vec4.add & ~15u}];
        g.reads.push_back(read);
        g.comps |= 1u << read.comp;
        g.first_load = std::min(g.first_load, loads->second.front());
    } else if (read.computed) single.push_back(read);
}

bool UboGroups::joins(const Key& key, const Group& group) const {
    const auto& [block, ubo, base, add] = key;
    const uint32_t comps = group.comps;
    const int count = std::popcount(comps);
    if (count < 2 || (count == 2 && !(comps & (comps >> 1))) || !m.available(base, block, group.first_load)) return false;
    return std::none_of(groups.begin(), groups.end(), [&, block = block, ubo = ubo, base = base, add = add](const auto& other) {
        const auto& [block2, ubo2, base2, add2] = other.first;
        return ubo2 == ubo && base2 == base && add2 == add && block2 != block && (other.second.comps & ~comps) && m.graph.dominates(block, block2);
    });
}

// (base + add) >> 4 in front of instruction `at`.
uint32_t UboGroups::vec4_index(Edit& edit, const Key& key, size_t at) const {
    const auto& [block, ubo, base, add] = key;
    const uint32_t type = m.ids[base].type;
    const auto emit = [&](uint32_t op, uint32_t x, uint32_t c) {
        const uint32_t by = edit.constant(type, c), id = edit.bound++;
        Words& code = edit.before[at];
        code.insert(code.end(), {head(op, 5), type, id, x, by});
        return id;
    };
    const uint32_t* w = m.words(m.ids[base].def);
    if (m.insts[m.ids[base].def].op == OpShiftLeftLogical && m.ids[w[4]].constant) {    // base = x << n
        const uint32_t x = w[3], n = m.ids[w[4]].value;
        const uint64_t max = ~value[x].bits.zero;
        if (n >= 4 && n < 32 && !m.ids[x].relaxed && m.ids[x].type == type && m.available(x, block, at) && (max << n) + add < (1ull << 32)) {
            const uint32_t element = n > 4 ? emit(OpShiftLeftLogical, x, n - 4) : x;
            return add ? emit(OpIAdd, element, add >> 4) : element;
        }
    }
    return emit(OpShiftRightLogical, add ? emit(OpIAdd, base, add) : base, 4);
}

void UboGroups::join(Edit& edit, const Key& key, const Group& group) {
    const uint32_t ubo = std::get<1>(key), vec4 = m.ids[ubo].vec4;
    uint32_t& pointer = m.uniform_ptr[vec4];
    if (!pointer) {
        pointer = edit.bound++;
        edit.decls.insert(edit.decls.end(), {head(OpTypePointer, 4), pointer, StorageUniform, vec4});
    }
    const uint32_t index = vec4_index(edit, key, group.first_load), chain = edit.bound++, whole = edit.bound++;
    Words& code = edit.before[group.first_load];
    code.insert(code.end(), {head(OpAccessChain, 6), pointer, chain, ubo, m.words(group.reads[0].chain)[4], index});
    code.insert(code.end(), {head(OpLoad, 4), vec4, whole, chain});
    for (const Read& read : group.reads) {
        const uint32_t id = m.words(read.chain)[2];
        edit.gone.insert(id);
        for (const size_t load : m.loads[id]) {
            const uint32_t* w = m.words(load);
            edit.replace[load] = {head(OpCompositeExtract, 5), w[1], w[2], whole, read.comp};
        }
    }
}

// The read stays a scalar load; its component becomes a constant and, where `index` is not 0, its vec4 index that value.
void UboGroups::name_component(Edit& edit, const Read& read, uint32_t index) const {
    const uint32_t* w = m.words(read.chain);
    edit.replace[read.chain] = {w[0], w[1], w[2], w[3], w[4], index ? index : w[5], edit.constant(m.ids[w[6]].type, read.comp)};
}

bool UboGroups::rewrite(Words& out) {
    Edit edit(m);
    for (const Read& read : single) name_component(edit, read, 0);
    for (const auto& [key, group] : groups) {
        if (joins(key, group)) {
            join(edit, key, group);
            continue;
        }
        const auto first = std::find_if(group.reads.begin(), group.reads.end(), [](const Read& r) { return r.computed; });
        if (first == group.reads.end()) continue;
        const uint32_t index = m.available(std::get<2>(key), std::get<0>(key), first->chain) ? vec4_index(edit, key, first->chain) : 0;
        for (const Read& read : group.reads)
            if (read.computed) name_component(edit, read, index);
    }
    if (edit.replace.empty()) return false;
    edit.write(out);
    return true;
}

}  // namespace

bool spirv_frag_ubo_groups(const std::vector<uint32_t>& in, std::vector<uint32_t>& out) {
    UboGroups pass{BlockReads(in), {}, {}, {}};
    return pass.find() && pass.rewrite(out);
}

}  // namespace nxrt::nvn::be::gpu
