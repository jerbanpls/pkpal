// SPDX-License-Identifier: GPL-3.0-or-later
// spirv_frag_fetch_sink (declared in nvn_spirv_patch.h): texture reads moved to the path that uses them.
//
// The translator reads a texture where the original shader did and keeps the result in local variables, often long before a branch that
// may not need it:
//
//   v = texelFetch(t, c).xy                            if (far) { .. }
//   if (far) { .. }                            ->      else { v = texelFetch(t, c).xy; .. v .. }
//   else { .. v .. }
//
// The read moves together with what hangs on it in its block: the shuffles, extracts and bitcasts of its result, the stores to local
// variables, reloads of those variables, and the arithmetic that only computes its coordinates. The new place is the start of the nearest
// block that dominates every use. In a loop, a value only the next round needs moves to the loop's continue block (a "latch" move), which a
// last round that leaves early never reaches.
//
// Proven before a read moves, otherwise it stays:
//  - the variables are local, only loaded and stored whole, and not Volatile, Coherent or NonUniform;
//  - no value that moves is used by anything that stays, and every load that can see a moved store comes after the new place;
//  - the old block dominates the new one, and the new one cannot run twice for one run of the old one: it sees the values of the latest run;
//  - no variable that the moved code reads is written between the two places;
//  - a read with implicit derivatives moves only between blocks outside loops that always run together, in a module that never ends or
//    demotes an invocation and has no switch, whose cases may fall through: the same pixels of a quad take part in it.
//
// Moving has to pay as well: what stays live up to the new place must not be wider than what no longer has to be.
#include "nvn_spirv_graph.h"
#include "nvn_spirv_patch.h"

#include <algorithm>
#include <cstdint>
#include <map>
#include <set>
#include <utility>
#include <vector>

namespace nxrt::nvn::be::gpu {
namespace {

using namespace spv;

constexpr uint32_t DecorationVolatile = 21, DecorationCoherent = 23, DecorationNonUniform = 5300, ImageOperandsLod = 2;

struct Site { int block; size_t inst; };
using Sites = std::vector<Site>;
using SiteMap = std::map<uint32_t, Sites>;

const Sites& sites(const SiteMap& map, uint32_t id) {
    static const Sites none;
    const auto it = map.find(id);
    return it == map.end() ? none : it->second;
}

// What one texture read takes along.
struct Move {
    int from = -1, to = -1;
    size_t read = 0;
    bool latch = false;
    std::set<size_t> insts;
    std::set<uint32_t> values;              // results of `insts`
    std::set<uint32_t> outputs;             // variables stored by `insts`
    std::set<uint32_t> shared;              // the outputs that other blocks store as well
    std::set<uint32_t> live_outputs;        // the outputs used outside `insts`
    std::map<uint32_t, size_t> inputs;      // variables loaded by `insts` -> the first load
    std::set<uint32_t> kept;                // values computed by what stays
    std::vector<uint8_t> between;           // by block: on a way from `from` to `to`
};

// The instructions that hang on one value.
struct Users {
    std::set<size_t> insts;
    std::set<uint32_t> values, outputs, shared;
    bool latch = false;
};

struct FetchSink {
    const Words& in;
    std::vector<Inst> insts;
    Graph graph;
    uint32_t bound = 0;
    bool splits_quads = false;                  // OpKill and the like, or a switch (cases may fall through), anywhere in the module
    std::vector<uint32_t> components, pointee;      // by type id; by variable id
    std::vector<uint8_t> is_texture, is_local;      // by id: a UniformConstant variable, a variable of the function
    std::vector<int> continue_of;                   // by block: for a loop's first block its continue block, else -1
    std::vector<int> def_block;                     // by id, -1: not a value of the function
    std::vector<size_t> def_inst;
    SiteMap stores, loads, uses;                    // of a local variable; of a value
    std::vector<uint8_t> moved;                     // by instruction
    std::vector<uint8_t> read_by_move;              // by variable: an input of an accepted move, so its stores have to stay
    std::map<uint32_t, int> moved_to;               // variable -> the block its store moved to
    std::vector<Move> moves;

    explicit FetchSink(const Words& words) : in(words) {}

    bool valid(uint32_t id) const { return id > 0 && id < bound; }
    const uint32_t* words(size_t inst) const { return &in[insts[inst].at]; }
    bool is_local_store(size_t i) const { return insts[i].op == OpStore && insts[i].len == 3 && valid(words(i)[1]) && is_local[words(i)[1]]; }
    uint32_t width(uint32_t type) const { return valid(type) ? components[type] : 1; }
    uint32_t value_width(uint32_t id) const { return width(words(def_inst[id])[1]); }

    bool read_module();
    void find_continue_blocks();
    void find_uses();
    bool always_reaches(int from, int to) const;
    bool is_movable_read(int b, size_t i) const;
    bool is_shared_output(uint32_t var, int b, size_t store) const;
    bool is_latch_output(uint32_t var, int b, size_t store) const;
    bool follow(uint32_t value, int b, bool reload, Users& found) const;
    void add_reloads(Move& m) const;
    bool find_destination(Move& m) const;
    bool add_inputs(Move& m) const;
    bool inputs_unchanged(Move& m) const;
    bool next_round_needs(uint32_t var, const Move& m) const;
    bool pays(const Move& m) const;
    bool plan(int b, size_t read, Move& m) const;
    void find_moves();
    Words rewrite() const;
};

bool FetchSink::read_module() {
    if (in.size() < 5 || !in[3] || in[3] > MaxBound || !decode(in, insts)) return false;
    bound = in[3];
    components.assign(bound, 1);
    pointee.assign(bound, 0);
    is_texture.assign(bound, 0);
    is_local.assign(bound, 0);
    std::vector<uint8_t> special(bound, 0), local_pointer(bound, 0);
    std::vector<uint32_t> pointer_to(bound, 0);
    uint32_t entry = 0;
    size_t first = 0, last = 0;
    for (size_t i = 0; i < insts.size(); ++i) {
        const uint32_t* w = words(i);
        const auto [at, op, len] = insts[i];
        if (op == OpGroupDecorate) return false;
        if (op == OpKill || op == OpTerminateInvocation || op == OpDemoteToHelperInvocation || op == OpSwitch) splits_quads = true;
        else if (op == OpEntryPoint && len >= 4 && w[1] == ModelFragment) entry = w[2];
        else if (op == OpDecorate && len >= 3 && valid(w[1])) {
            if (w[2] == DecorationVolatile || w[2] == DecorationCoherent || w[2] == DecorationNonUniform) special[w[1]] = 1;
        } else if (op == OpTypeVector && len == 4 && valid(w[1])) components[w[1]] = w[3];
        else if (op == OpTypePointer && len == 4 && valid(w[1]) && valid(w[3])) {
            pointer_to[w[1]] = w[3];
            local_pointer[w[1]] = w[2] == StorageFunction;
        } else if (op == OpVariable && len >= 4 && valid(w[1]) && valid(w[2]) && !special[w[2]]) {
            if (w[3] == StorageUniformConstant) is_texture[w[2]] = 1;
            if (len == 4 && w[3] == StorageFunction && local_pointer[w[1]] && first && !last) {
                is_local[w[2]] = 1;
                pointee[w[2]] = pointer_to[w[1]];
            }
        } else if (op == OpFunction && len == 5 && w[2] == entry) first = i;
        else if (op == OpFunctionEnd && first && !last) last = i;
    }
    return entry && last && graph.build(in, insts, first, last, true);
}

// A loop's first block is its header, or the block after a header that holds nothing.
void FetchSink::find_continue_blocks() {
    continue_of.assign(graph.blocks.size(), -1);
    for (size_t b = 0; b < graph.blocks.size(); ++b)
        for (size_t i = graph.blocks[b].beg + 1; i < graph.blocks[b].end; ++i)
            if (insts[i].op == OpLoopMerge && insts[i].len >= 4 && valid(words(i)[2])) continue_of[b] = graph.block_of[words(i)[2]];
    for (size_t b = 0; b < graph.blocks.size(); ++b) {
        if (continue_of[b] >= 0 || graph.blocks[b].preds.size() != 1) continue;
        const int header = graph.blocks[b].preds[0];
        const Graph::Block& h = graph.blocks[header];
        if (h.end - h.beg == 3 && insts[h.beg + 1].op == OpLoopMerge && insts[h.beg + 2].op == OpBranch) continue_of[b] = continue_of[header];
    }
}

void FetchSink::find_uses() {
    def_block.assign(bound, -1);
    def_inst.assign(bound, insts.size());
    const auto each = [&](auto&& visit) {
        for (size_t b = 0; b < graph.blocks.size(); ++b)
            for (size_t i = graph.blocks[b].beg + 1; i < graph.blocks[b].end; ++i)
                if (insts[i].op != OpVariable) visit(Site{int(b), i}, words(i), insts[i].op, insts[i].len);
    };
    each([&](Site s, const uint32_t* w, uint32_t op, uint32_t len) {
        if (!has_result(op) || len < 3 || !valid(w[2])) return;
        def_block[w[2]] = s.block;
        def_inst[w[2]] = s.inst;
    });
    const auto use = [&](uint32_t id, Site s) { if (valid(id) && def_block[id] >= 0) uses[id].push_back(s); };
    each([&](Site s, const uint32_t* w, uint32_t op, uint32_t len) {
        if (is_local_store(s.inst)) {
            stores[w[1]].push_back(s);
            use(w[2], s);
        } else if (op == OpLoad && len == 4 && valid(w[3]) && is_local[w[3]]) {
            loads[w[3]].push_back(s);
        } else {
            for (uint32_t k = has_result(op) ? 3 : 1; k < len; ++k) {
                if (!is_id(op, len, k)) continue;
                if (valid(w[k]) && is_local[w[k]]) is_local[w[k]] = 0;      // its address goes elsewhere: not followed any more
                else use(w[k], s);
            }
        }
    });
}

// Every way from one block to the function's end goes through the other one.
bool FetchSink::always_reaches(int from, int to) const {
    std::vector<uint8_t> seen(graph.blocks.size(), 0);
    std::vector<int> work{from};
    seen[from] = 1;
    while (!work.empty()) {
        const int b = work.back();
        work.pop_back();
        if (b == to) continue;
        if (graph.blocks[b].succs.empty()) return false;
        for (int s : graph.blocks[b].succs)
            if (!seen[s]) {
                seen[s] = 1;
                work.push_back(s);
            }
    }
    return true;
}

// A fetch or sample with no image operands but a level of detail.
bool FetchSink::is_movable_read(int b, size_t i) const {
    const auto [at, op, len] = insts[i];
    const bool implicit = op == OpImageSampleImplicitLod;
    if (op != OpImageFetch && op != OpImageSampleExplicitLod && !(implicit && !splits_quads && graph.loop_depth[b] == 0)) return false;
    const uint32_t* w = words(i);
    return valid(w[2]) && (len == 5 || (len == 6 && !w[5]) || (len == 7 && !implicit && w[5] == ImageOperandsLod));
}

// The variable has other stores, but this one comes before them and before every load.
bool FetchSink::is_shared_output(uint32_t var, int b, size_t store) const {
    const auto after = [&](const Site& s) { return s.block != b && graph.dominates(b, s.block); };
    const Sites &st = sites(stores, var), &ld = sites(loads, var);
    return std::all_of(st.begin(), st.end(), [&](const Site& s) { return s.inst == store || after(s); }) && std::all_of(ld.begin(), ld.end(), after);
}

// The store is for the next round of a loop: every load is earlier in the same block, every other store before the loop.
bool FetchSink::is_latch_output(uint32_t var, int b, size_t store) const {
    if (continue_of[b] < 0 || graph.loop_depth[b] != 1) return false;
    const Sites &st = sites(stores, var), &ld = sites(loads, var);
    return !ld.empty() && std::all_of(ld.begin(), ld.end(), [&](const Site& s) { return s.block == b && s.inst < store; }) &&
           std::all_of(st.begin(), st.end(), [&](const Site& s) { return s.inst == store || (s.block != b && !graph.dominates(b, s.block)); });
}

// Everything that hangs on a value, down to the stores. False when some of it cannot move. `reload`: the value is a variable loaded again.
bool FetchSink::follow(uint32_t value, int b, bool reload, Users& found) const {
    std::vector<uint32_t> work{value};
    found.values.insert(value);
    while (!work.empty()) {
        const Sites& users = sites(uses, work.back());
        work.pop_back();
        if (users.empty()) return false;
        for (const Site& s : users) {
            if (s.block != b || moved[s.inst]) return false;
            const uint32_t* w = words(s.inst);
            const auto [at, op, len] = insts[s.inst];
            if (is_local_store(s.inst) && !read_by_move[w[1]]) {
                if (sites(stores, w[1]).size() != 1) {
                    if (reload ? !is_shared_output(w[1], b, s.inst) : !is_latch_output(w[1], b, s.inst)) return false;
                    if (reload) found.shared.insert(w[1]);
                    else found.latch = true;
                }
                found.insts.insert(s.inst);
                found.outputs.insert(w[1]);
            } else if ((op == OpVectorShuffle || op == OpCompositeExtract || op == OpBitcast) && len >= 4 && valid(w[2])) {
                if (!found.insts.insert(s.inst).second) continue;
                found.values.insert(w[2]);
                work.push_back(w[2]);
            } else {
                return false;
            }
        }
    }
    return !found.outputs.empty();
}

// Loads of a moved variable later in the same block, when all that hangs on them can move too. Those can feed further ones.
void FetchSink::add_reloads(Move& m) const {
    bool added = true;
    for (int round = 0; round < 3 && added; ++round) {
        added = false;
        const std::vector<uint32_t> vars(m.outputs.begin(), m.outputs.end());
        for (uint32_t var : vars) {
            if (m.shared.count(var)) continue;
            const size_t store = sites(stores, var).front().inst;       // the only one
            for (const Site& load : sites(loads, var)) {
                if (load.block != m.from || load.inst < store || moved[load.inst] || m.insts.count(load.inst)) continue;
                Users found;
                if (!follow(words(load.inst)[2], m.from, true, found)) continue;
                m.insts.insert(load.inst);
                m.insts.insert(found.insts.begin(), found.insts.end());
                m.values.insert(found.values.begin(), found.values.end());
                m.shared.insert(found.shared.begin(), found.shared.end());
                for (uint32_t out : found.outputs) added |= m.outputs.insert(out).second;
            }
        }
    }
}

bool FetchSink::find_destination(Move& m) const {
    if (m.latch) {
        m.to = continue_of[m.from];
        m.live_outputs = m.outputs;
    } else {
        std::vector<int> blocks;
        const auto need = [&](const Site& s, uint32_t var) {
            if (!graph.reachable[s.block]) return;
            blocks.push_back(s.block);
            m.live_outputs.insert(var);
        };
        for (uint32_t var : m.outputs) {
            for (const Site& load : sites(loads, var)) {
                if (m.insts.count(load.inst)) continue;
                if (load.block == m.from) return false;
                need(load, var);
            }
            if (!m.shared.count(var)) continue;
            for (const Site& store : sites(stores, var))
                if (!m.insts.count(store.inst)) need(store, var);
        }
        m.to = graph.common_dominator(blocks);
    }
    if (m.to < 0 || m.to == m.from || !graph.dominates(m.from, m.to)) return false;
    if (insts[m.read].op == OpImageSampleImplicitLod && (m.latch || graph.loop_depth[m.to] != 0 || !always_reaches(m.from, m.to))) return false;
    return m.latch ? graph.loop_depth[m.to] == graph.loop_depth[m.from] : graph.loop_depth[m.to] <= graph.loop_depth[m.from];
}

bool is_address_math(uint32_t op) {
    switch (op) {
        case OpCompositeConstruct: case OpCompositeExtract: case OpVectorShuffle: case OpBitcast: case OpIAdd: case OpISub:
        case OpShiftRightLogical: case OpShiftLeftLogical: case OpBitwiseAnd: return true;
        default: return false;
    }
}

// What the moved code reads: computations only it uses move too, other values have to be there at the new place.
bool FetchSink::add_inputs(Move& m) const {
    const uint32_t* read = words(m.read);
    std::vector<uint32_t> work{read[3], read[4]};
    if (insts[m.read].len == 7) work.push_back(read[6]);
    for (size_t i : m.insts)
        if (insts[i].op == OpVectorShuffle && insts[i].len >= 5)
            for (uint32_t k : {3, 4})
                if (!m.values.count(words(i)[k])) work.push_back(words(i)[k]);
    std::set<uint32_t> seen;
    while (!work.empty()) {
        const uint32_t id = work.back();
        work.pop_back();
        if (!valid(id) || !seen.insert(id).second || def_block[id] < 0) continue;
        const size_t def = def_inst[id];
        const uint32_t* w = words(def);
        const auto [at, op, len] = insts[def];
        if (def_block[id] == m.from) {
            if (moved[def]) return false;
            const Sites& users = sites(uses, id);
            const bool only_here = std::all_of(users.begin(), users.end(), [&](const Site& s) { return m.insts.count(s.inst) != 0; });
            const bool load = op == OpLoad && len == 4 && valid(w[3]) && (is_texture[w[3]] || is_local[w[3]]);
            if (only_here && (load || (op == OpImage && len == 4) || is_address_math(op))) {
                m.insts.insert(def);
                m.values.insert(id);
                if (load && is_local[w[3]]) {
                    const auto [it, added] = m.inputs.try_emplace(w[3], def);
                    if (!added) it->second = std::min(it->second, def);
                } else if (!load) {
                    for (uint32_t k = 3; k < len; ++k)
                        if (is_id(op, len, k)) work.push_back(w[k]);
                }
                continue;
            }
        } else if (!graph.dominates(def_block[id], m.to)) {
            return false;
        }
        if (op == OpSampledImage) return false;         // has to be used in the block that makes it
        m.kept.insert(id);
    }
    return std::all_of(m.values.begin(), m.values.end(), [&](uint32_t id) {
        const Sites& users = sites(uses, id);
        return std::all_of(users.begin(), users.end(), [&](const Site& s) { return m.insts.count(s.inst) != 0; });
    });
}

bool FetchSink::inputs_unchanged(Move& m) const {
    m.between.assign(graph.blocks.size(), 0);
    std::vector<int> work{m.to};
    while (!work.empty()) {
        const int b = work.back();
        work.pop_back();
        for (int p : graph.blocks[b].preds) {
            if (!graph.reachable[p] || p == m.from || m.between[p]) continue;
            m.between[p] = 1;
            work.push_back(p);
        }
    }
    if (m.between[m.to]) return false;                  // could run again without the old block
    for (const auto& [var, load] : m.inputs) {
        if (const auto it = moved_to.find(var); it != moved_to.end() && !graph.dominates(it->second, m.to)) return false;
        for (const Site& s : sites(stores, var))
            if (m.between[s.block] || (s.block == m.from && s.inst > load)) return false;
    }
    return true;
}

// The variable is live up to the continue block anyway, so reading it there costs no register.
bool FetchSink::next_round_needs(uint32_t var, const Move& m) const {
    const auto dominated = [&](const Site& s) { return s.block != m.from && graph.dominates(m.from, s.block); };
    const Sites &st = sites(stores, var), &ld = sites(loads, var);
    const auto earlier = [&](const Site& s) { return s.block != m.from && graph.dominates(s.block, m.from); };
    if (!st.empty() && std::all_of(st.begin(), st.end(), earlier)) return true;
    if (std::any_of(ld.begin(), ld.end(), dominated)) return true;
    for (const Site& load : ld) {                       // or copied to a variable that is
        if (load.block != m.from || m.insts.count(load.inst)) continue;
        for (const Site& copy : sites(uses, words(load.inst)[2])) {
            if (copy.block != m.from || !is_local_store(copy.inst)) continue;
            const Sites& again = sites(loads, words(copy.inst)[1]);
            const auto live = [&](const Site& s) { return (s.block == m.from && s.inst < copy.inst) || dominated(s); };
            if (std::any_of(again.begin(), again.end(), live)) return true;
        }
    }
    return false;
}

// Compares, in vector components, what need not stay live up to the new place with what now has to.
bool FetchSink::pays(const Move& m) const {
    uint32_t freed = 0, held = 0;
    for (uint32_t var : m.live_outputs) freed += width(pointee[var]);
    freed = std::min(freed, 4u);                        // one read gives no more than that
    for (const auto& [var, load] : m.inputs)
        if (!m.latch || !next_round_needs(var, m)) held += width(pointee[var]);
    for (uint32_t id : m.kept) held += value_width(id);
    if (m.latch) return held < freed;
    if (!always_reaches(m.from, m.to)) return held <= freed;        // some pixels skip the read
    // Nobody skips it: only worth it to keep registers free during a loop.
    const int depth = graph.loop_depth[m.from];
    bool over_loop = depth > 0;
    for (size_t b = 0; b < graph.blocks.size(); ++b) over_loop |= m.between[b] && graph.loop_depth[b] > depth;
    return over_loop && held < freed;
}

bool FetchSink::plan(int b, size_t read, Move& m) const {
    Users found;
    if (!follow(words(read)[2], b, false, found) || (found.latch && found.outputs.size() != 1)) return false;
    m.from = b;
    m.read = read;
    m.latch = found.latch;
    m.insts = std::move(found.insts);
    m.insts.insert(read);
    m.values = std::move(found.values);
    m.outputs = std::move(found.outputs);
    if (!m.latch) add_reloads(m);
    return find_destination(m) && add_inputs(m) && inputs_unchanged(m) && pays(m);
}

void FetchSink::find_moves() {
    moved.assign(insts.size(), 0);
    read_by_move.assign(bound, 0);
    for (int b : graph.order) {
        for (size_t i = graph.blocks[b].beg + 1; i < graph.blocks[b].end; ++i) {
            Move m;
            if (moved[i] || !is_movable_read(b, i) || !plan(b, i, m)) continue;
            for (size_t k : m.insts) moved[k] = 1;
            for (const auto& [var, load] : m.inputs) read_by_move[var] = 1;
            for (uint32_t var : m.outputs) moved_to[var] = m.to;
            moves.push_back(std::move(m));
        }
    }
}

Words FetchSink::rewrite() const {
    std::map<size_t, std::vector<size_t>> before;       // instruction -> the moved ones that go in front of it, in the order of the moves
    for (const Move& m : moves) {
        size_t at = graph.blocks[m.to].beg + 1;
        while (at < graph.blocks[m.to].end && (insts[at].op == OpVariable || insts[at].op == OpPhi)) ++at;
        before[at].insert(before[at].end(), m.insts.begin(), m.insts.end());
    }
    Words out(in.begin(), in.begin() + 5);
    out.reserve(in.size());
    const auto copy = [&](size_t i) { out.insert(out.end(), words(i), words(i) + insts[i].len); };
    for (size_t i = 0; i < insts.size(); ++i) {
        if (const auto it = before.find(i); it != before.end()) std::for_each(it->second.begin(), it->second.end(), copy);
        if (!moved[i]) copy(i);
    }
    return out;
}

}  // namespace

bool spirv_frag_fetch_sink(const std::vector<uint32_t>& in, std::vector<uint32_t>& out) {
    FetchSink pass(in);
    if (!pass.read_module()) return false;
    pass.find_continue_blocks();
    pass.find_uses();
    pass.find_moves();
    if (pass.moves.empty()) return false;
    out = pass.rewrite();
    return true;
}

}  // namespace nxrt::nvn::be::gpu
