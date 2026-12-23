// SPDX-License-Identifier: GPL-3.0-or-later
// spirv_ubo_whole_vec4 (declaration and contract in nvn_spirv_patch.h): uniform block reads whose vec4 index is computed in the shader.
//
// The translator declares a constant buffer as struct { vec4 data[]; } and reads a 32-bit word at byte offset b as data[b >> 4][(b >> 2) & 3].
// For a table of matrices b is (element << 6) + constant: the component is a constant, but the module does not say so, and a mobile
// compiler that cannot prove it (Mesa's ir3 on Adreno) loads the vec4 and selects the component at run time, once for each word. The
// rewrite names the constant component, and the words of one vec4 read in one block become one vec4 load with the components taken from it.
//
// What is proven, per 32-bit value: bits known to be 0 or 1 (Known), and the value as (base + add) >> shift, where base has its low 4
// bits clear and add is a multiple of 4 (Origin). Both follow SSA values through a module, and a local variable only inside one block,
// where the last store is the value. 32-bit wrap-around does not matter: base gives no carry from the low 4 bits.
#include "nvn_spirv_graph.h"
#include "nvn_spirv_patch.h"

#include <algorithm>
#include <map>
#include <tuple>
#include <unordered_map>

namespace nxrt::nvn::be::gpu {
namespace {

enum : uint32_t {
    OpName = 5, OpExtInst = 12, OpEntryPoint = 15, OpTypeInt = 21, OpTypeFloat = 22, OpTypeVector = 23, OpTypeArray = 28, OpTypeStruct = 30,
    OpTypePointer = 32, OpConstant = 43, OpFunction = 54, OpFunctionEnd = 56, OpVariable = 59, OpLoad = 61, OpStore = 62, OpAccessChain = 65,
    OpInBoundsAccessChain = 66, OpDecorate = 71, OpMemberDecorate = 72, OpGroupDecorate = 74, OpVectorShuffle = 79, OpCompositeExtract = 81, OpBitcast = 124,
    OpIAdd = 128, OpShiftRightLogical = 194, OpShiftLeftLogical = 196, OpBitwiseOr = 197, OpBitwiseAnd = 199, OpLabel = 248, OpDecorateId = 332,
    OpDecorateString = 5632,
    DecorationBlock = 2, DecorationArrayStride = 6, DecorationOffset = 35, DecorationNonUniform = 5300,
    StorageUniform = 2, StorageFunction = 7,
    ModelVertex = 0,
};

using spv::Inst;
using spv::Known;
using spv::add_constant;
struct Origin { uint32_t base = 0, add = 0, shift = 0; };         // (base + add) >> shift; base 0: nothing known
struct Value { Known bits; Origin from; };

// One access chain with a computed component that is proven constant.
struct Read {
    size_t chain;              // instruction index of the access chain
    uint32_t comp;             // the component
};

struct Module {
    const std::vector<uint32_t>& in;
    std::vector<Inst> insts;
    size_t first_fn = 0;
    std::unordered_map<uint32_t, uint32_t> int_const;                  // 32-bit integer constant -> value
    std::map<std::pair<uint32_t, uint32_t>, uint32_t> const_id;        // (type, value) -> id
    std::map<uint32_t, uint32_t> uniform_ptr;                          // pointee type -> Uniform pointer type
    std::unordered_map<uint32_t, uint32_t> type_of;                    // 32-bit integer value -> its type
    std::map<uint32_t, std::pair<uint32_t, uint32_t>> blocks;          // uniform block { vec4 data[] } -> (vec4 type, its element type)
    std::unordered_map<uint32_t, bool> locals;                         // 32-bit integer local variable -> only loaded and stored whole
    std::unordered_map<uint32_t, size_t> chains;                       // access chain into one of `blocks` -> instruction index
    std::unordered_map<uint32_t, std::vector<size_t>> loads;           // such a chain -> its loads; no entry: used in another way or place

    explicit Module(const std::vector<uint32_t>& words) : in(words) {}
    const uint32_t* words(size_t i) const { return &in[insts[i].at]; }
    bool declarations();
    void uses();
};

// A vertex module's types, constants and variables. False: another stage, or no uniform block of the translator's form.
bool Module::declarations() {
    std::map<uint32_t, uint32_t> vec4, array, member0, pointee, scalar;   // type -> element / first member / pointee; scalar: 32-bit int or float
    std::map<uint32_t, bool> stride16, block, offset0, integer;
    std::map<uint32_t, uint32_t> storage;
    bool vertex = false;
    for (size_t i = 0; i < insts.size(); ++i) {
        const uint32_t* w = words(i);
        const uint32_t op = insts[i].op, len = insts[i].len;
        if (op == OpFunction) { first_fn = i; break; }
        if (op == OpEntryPoint && len >= 4) {
            if (w[1] != ModelVertex) return false;
            vertex = true;
        } else if (op == OpGroupDecorate) return false;              // a group may decorate a chain this rewrite removes; the translator writes none
        else if (op == OpTypeInt && len == 4 && w[2] == 32) integer[w[1]] = true, scalar[w[1]] = 1;
        else if (op == OpTypeFloat && len == 3 && w[2] == 32) scalar[w[1]] = 1;
        else if (op == OpTypeVector && len == 4 && w[3] == 4 && scalar.count(w[2])) vec4[w[1]] = w[2];
        else if (op == OpTypeArray && len == 4) array[w[1]] = w[2];
        else if (op == OpTypeStruct && len >= 3) member0[w[1]] = w[2];
        else if (op == OpDecorate && len == 3 && w[2] == DecorationBlock) block[w[1]] = true;
        else if (op == OpDecorate && len == 4 && w[2] == DecorationArrayStride && w[3] == 16) stride16[w[1]] = true;
        else if (op == OpMemberDecorate && len == 5 && w[2] == 0 && w[3] == DecorationOffset && w[4] == 0) offset0[w[1]] = true;
        else if (op == OpTypePointer && len == 4) {
            storage[w[1]] = w[2], pointee[w[1]] = w[3];
            if (w[2] == StorageUniform) uniform_ptr[w[3]] = w[1];
        } else if (op == OpConstant && len == 4 && integer.count(w[1])) {
            int_const[w[2]] = w[3], const_id[{w[1], w[3]}] = w[2], type_of[w[2]] = w[1];
        } else if (op == OpVariable && len >= 4 && w[3] == StorageUniform) {
            const uint32_t st = pointee[w[1]];
            if (!block.count(st) || !offset0.count(st) || !member0.count(st)) continue;
            const uint32_t arr = member0[st];
            if (stride16.count(arr) && array.count(arr) && vec4.count(array[arr])) blocks[w[2]] = {array[arr], vec4[array[arr]]};
        }
    }
    if (!vertex || blocks.empty() || !first_fn) return false;
    for (size_t i = first_fn; i < insts.size(); ++i) {
        const uint32_t* w = words(i);
        const uint32_t op = insts[i].op, len = insts[i].len;
        if (op == OpVariable && len >= 4 && w[3] == StorageFunction && integer.count(pointee[w[1]])) locals[w[2]] = true;
        else if ((op == OpAccessChain || op == OpInBoundsAccessChain) && len == 7 && blocks.count(w[3])) chains[w[2]] = i;
        else if (len >= 4 && integer.count(w[1]) && (op == OpLoad || op == OpBitcast || op == OpIAdd || (op >= OpShiftRightLogical && op <= OpBitwiseAnd)))
            type_of[w[2]] = w[1];
    }
    return !chains.empty();
}

// Words that hold numbers, not ids, in the instructions every module is full of.
bool literal(uint32_t op, uint32_t j) { return (op == OpExtInst && j == 4) || (op == OpCompositeExtract && j > 3) || (op == OpVectorShuffle && j > 4); }

// How the local variables and the chains are used. Any other word that equals the id counts as a use this rewrite does not know, a literal
// `literal` does not name too: at worst a read stays as it is.
void Module::uses() {
    std::map<uint32_t, uint32_t> block_of;                             // chain -> label of its block
    std::map<uint32_t, bool> other;
    uint32_t label = 0;
    for (size_t i = 0; i < first_fn; ++i)
        if (insts[i].op == OpDecorate && insts[i].len == 3 && words(i)[2] == DecorationNonUniform) other[words(i)[1]] = true;
    for (size_t i = first_fn; i < insts.size(); ++i) {
        const uint32_t* w = words(i);
        const uint32_t op = insts[i].op, len = insts[i].len;
        if (op == OpLabel) { label = w[1]; continue; }
        if (op == OpVariable) continue;
        for (uint32_t j = 1; j < len; ++j) {
            if (literal(op, j)) continue;
            const bool plain_load = op == OpLoad && len == 4 && j == 3;
            if (const auto v = locals.find(w[j]); v != locals.end() && !plain_load && !(op == OpStore && len == 3 && j == 1)) v->second = false;
            const auto c = chains.find(w[j]);
            if (c == chains.end()) continue;
            if (c->second == i && j == 2) block_of[w[j]] = label;
            else if (plain_load && block_of.count(w[j]) && block_of[w[j]] == label && w[1] == blocks[words(c->second)[3]].second && !other.count(w[2]))
                loads[w[j]].push_back(i);
            else other[w[j]] = true;
        }
    }
    for (const auto& [id, yes] : other) loads.erase(id);
}

}  // namespace

bool spirv_ubo_whole_vec4(const std::vector<uint32_t>& in, std::vector<uint32_t>& out, int* reads) {
    Module m(in);
    if (!spv::decode(in, m.insts)) return false;
    for (const Inst& n : m.insts)
        if (n.op == OpLabel && n.len < 2) return false;   // the code below reads a label's id without a test
    if (!m.declarations()) return false;
    m.uses();

    // the values, in module order (a definition comes before its uses there, OpPhi aside, which proves nothing here)
    std::unordered_map<uint32_t, Value> values, stored;    // SSA value; local variable -> the value last stored in this block
    for (const auto& [id, c] : m.int_const) values[id] = {{~c, c}, {}};
    auto origin = [&](uint32_t id) -> Origin {
        const Value& v = values[id];
        if (v.from.base || (v.bits.zero & 15) != 15 || !m.type_of.count(id) || m.int_const.count(id)) return v.from;
        return {id, 0, 0};
    };
    using Vec4Key = std::tuple<uint32_t, uint32_t, uint32_t, uint32_t>;     // block label, uniform block, base, byte offset of the vec4 from it
    std::map<Vec4Key, std::vector<Read>> groups;
    std::vector<Read> single;
    uint32_t label = 0;
    for (size_t i = m.first_fn; i < m.insts.size(); ++i) {
        const uint32_t* w = m.words(i);
        const uint32_t op = m.insts[i].op, len = m.insts[i].len;
        if (op == OpLabel) { label = w[1]; stored.clear(); continue; }
        if (op == OpStore && len == 3 && m.locals.count(w[1]) && m.locals[w[1]]) { stored[w[1]] = {values[w[2]].bits, origin(w[2])}; continue; }
        if (len == 7 && m.chains.count(w[2]) && m.chains[w[2]] == i) {
            const uint32_t first = w[4], vec = w[5], comp = w[6];
            if (!m.int_const.count(first) || m.int_const[first] != 0 || m.int_const.count(comp) || !m.type_of.count(comp)) continue;
            const Known k = values[comp].bits;
            if ((k.zero | k.one) != ~0u || k.one > 3) continue;
            const Origin o = values[vec].from;
            if (o.base && o.shift == 4 && m.loads.count(w[2])) groups[{label, w[3], o.base, o.add & ~15u}].push_back({i, k.one});
            else single.push_back({i, k.one});
            continue;
        }
        if (len < 4 || !m.type_of.count(w[2]) || m.type_of[w[2]] != w[1]) continue;
        Value r;
        if (op == OpLoad && len == 4) {
            if (const auto s = stored.find(w[3]); s != stored.end()) r = s->second;
        } else if (op == OpBitcast && m.type_of.count(w[3])) {
            r = {values[w[3]].bits, origin(w[3])};
        } else if (len == 5) {
            const uint32_t a = w[3], b = w[4];
            const Known ka = values[a].bits, kb = values[b].bits;
            const bool by_const = m.int_const.count(b) != 0;
            const uint32_t c = by_const ? m.int_const[b] : 0;
            if (op == OpBitwiseAnd) r.bits = {ka.zero | kb.zero, ka.one & kb.one};
            else if (op == OpBitwiseOr) r.bits = {ka.zero & kb.zero, ka.one | kb.one};
            else if (op == OpShiftLeftLogical && by_const && c < 32) r.bits = {(ka.zero << c) | ((1u << c) - 1), ka.one << c};
            else if (op == OpShiftRightLogical && by_const && c < 32) {
                r.bits = {(ka.zero >> c) | ~(~0u >> c), ka.one >> c};
                const Origin o = origin(a);
                if (o.base && (c == 2 || c == 4) && o.shift + c <= 4) r.from = {o.base, o.add, o.shift + c};
            } else if (op == OpIAdd && (by_const || m.int_const.count(a))) {
                const uint32_t x = by_const ? a : b, add = by_const ? c : m.int_const[a];
                r.bits = add_constant(values[x].bits, add);
                const Origin o = origin(x);
                if (o.base && !o.shift && !(add & 3)) r.from = {o.base, o.add + add, 0};
            }
        }
        values[w[2]] = r;
    }

    int count = static_cast<int>(single.size());
    for (const auto& [key, rs] : groups) count += static_cast<int>(rs.size());
    if (reads) *reads = count;
    if (!count) return false;

    uint32_t bound = in[3];
    std::vector<uint32_t> decls;
    auto constant = [&](uint32_t type, uint32_t value) {
        uint32_t& id = m.const_id[{type, value}];
        if (!id) id = bound++, decls.insert(decls.end(), {(4u << 16) | OpConstant, type, id, value});
        return id;
    };
    std::map<size_t, uint32_t> component;                              // chain -> constant that replaces its last index
    std::map<size_t, std::vector<uint32_t>> before;                    // instruction -> words to put before it
    std::map<size_t, std::pair<uint32_t, uint32_t>> extract;           // load -> (vec4 value, component)
    std::map<uint32_t, bool> gone;                                     // chains nothing uses any more
    auto name_component = [&](const Read& r) { component[r.chain] = constant(m.type_of[m.words(r.chain)[6]], r.comp); };
    for (const Read& r : single) name_component(r);
    for (const auto& [key, rs] : groups) {
        const auto& [block_label, ubo, base, add] = key;
        uint32_t comps = 0;
        size_t first = m.insts.size();
        for (const Read& r : rs) {
            comps |= 1u << r.comp;
            for (const size_t l : m.loads[m.words(r.chain)[2]]) first = std::min(first, l);
        }
        if (!(comps & (comps - 1))) {     // one component only: a scalar load is the smaller one
            for (const Read& r : rs) name_component(r);
            continue;
        }
        const uint32_t type = m.type_of[base], vec4 = m.blocks[ubo].first;
        uint32_t& ptr = m.uniform_ptr[vec4];
        if (!ptr) ptr = bound++, decls.insert(decls.end(), {(4u << 16) | OpTypePointer, ptr, StorageUniform, vec4});
        std::vector<uint32_t>& b = before[first];
        uint32_t bytes = base;
        if (add) {
            const uint32_t c = constant(type, add);
            bytes = bound++;
            b.insert(b.end(), {(5u << 16) | OpIAdd, type, bytes, base, c});
        }
        const uint32_t four = constant(type, 4), index = bound++, chain = bound++, value = bound++;
        b.insert(b.end(), {(5u << 16) | OpShiftRightLogical, type, index, bytes, four});
        b.insert(b.end(), {(6u << 16) | OpAccessChain, ptr, chain, ubo, m.words(rs[0].chain)[4], index});
        b.insert(b.end(), {(4u << 16) | OpLoad, vec4, value, chain});
        for (const Read& r : rs) {
            const uint32_t id = m.words(r.chain)[2];
            gone[id] = true;
            for (const size_t l : m.loads[id]) extract[l] = {value, r.comp};
        }
    }

    out.assign(in.begin(), in.begin() + 5);
    out[3] = bound;
    out.reserve(in.size() + decls.size() + 64);
    for (size_t i = 0; i < m.insts.size(); ++i) {
        const uint32_t* w = m.words(i);
        const uint32_t op = m.insts[i].op, len = m.insts[i].len;
        if (i == m.first_fn) out.insert(out.end(), decls.begin(), decls.end());
        if ((op == OpName || op == OpDecorate || op == OpDecorateId || op == OpDecorateString) && len > 1 && gone.count(w[1])) continue;
        if ((op == OpAccessChain || op == OpInBoundsAccessChain) && len > 2 && gone.count(w[2])) continue;
        if (const auto b = before.find(i); b != before.end()) out.insert(out.end(), b->second.begin(), b->second.end());
        if (const auto e = extract.find(i); e != extract.end()) {
            out.insert(out.end(), {(5u << 16) | OpCompositeExtract, w[1], w[2], e->second.first, e->second.second});
            continue;
        }
        out.insert(out.end(), w, w + len);
        if (const auto c = component.find(i); c != component.end()) out.back() = c->second;
    }
    return true;
}

}  // namespace nxrt::nvn::be::gpu
