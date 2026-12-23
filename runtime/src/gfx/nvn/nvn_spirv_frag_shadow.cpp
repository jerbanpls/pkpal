// SPDX-License-Identifier: GPL-3.0-or-later
// spirv_frag_shadow_loops (declaration and contract in nvn_spirv_patch.h): first the repeated minimums go (nvn_spirv_frag_min.cpp), then
// the 16 unrolled taps of a point light's shadow become a loop of four rows again.
//
// The taps form a 4 x 4 grid of directions around the light. Each direction is divided by its largest component, and one block holds all
// of it, which a mobile compiler turns into a long list of live values:
//     for every j, i:  d = (x0 + dx * i, y0 + dy * j, z0 + dzv * j + dzu * i)          (each written as repeated additions)
//                      r = 1 / max(|d.x|, |d.y|, |d.z|)
//                      tap[j][i] = textureDref(map, vec4(d * r, layer), depth)
//     result = (tap[0][0] + tap[0][1] + ... + tap[3][3]) * (1 / 16)
// becomes
//     y = y0; z = z0; sum = 0
//     for j in 0..3:  four taps at x0, x0 + dx, ... and z, z + dzu, ...;  sum = j ? sum + tap0 : tap0;  sum += the other three
//                     y += dy; z += dzv
//     result = sum * (1 / 16)
//
// What is proven before a block changes (Taps::match):
//   - no value of the block is used outside it, and it has no side effect but stores to local variables;
//   - x0, dx, y0, ... are values local variables hold when the block starts, and every coordinate is the sum above with its additions in
//     the order the loop does them, so each rounding step is the same; the same holds for the sum of the taps;
//   - all taps read one map with one layer and one depth, which the instructions of the block compute from constants, uniform blocks and
//     local variables it does not store to;
//   - every variable it stores that is read later holds a value the loop can hand out: the result, a partial sum, a tap, or a coordinate.
// The loop always runs four times, so the four pixels of a quad stay together and an implicit level of detail is the one it was.
#include "nvn_spirv_frag_module.h"
#include "nvn_spirv_patch.h"

#include <algorithm>
#include <set>

namespace nxrt::nvn::be::gpu {
namespace {
using namespace spv;
using namespace shadow;

constexpr uint32_t DimCube = 3;
constexpr size_t Grid = 4, TapCount = Grid * Grid;

// A sum in the order of its additions: ((t0 + t1) + t2) + ... The first two terms are sorted, as a + b is b + a. Empty: not such a sum.
using Chain = std::vector<uint32_t>;

Chain chain_add(Chain a, Chain b) {
    if (b.size() != 1) a.swap(b);
    if (b.size() != 1 || a.empty()) return {};
    a.push_back(b[0]);
    if (a.size() == 2) std::sort(a.begin(), a.end());
    return a;
}

Chain chain_of(uint32_t first, std::initializer_list<std::pair<uint32_t, size_t>> steps) {
    Chain out{first};
    for (const auto& [term, times] : steps)
        for (size_t k = 0; k < times; ++k) out = chain_add(std::move(out), {term});
    return out;
}

// What an instruction of the block computes.
struct Value {
    enum Kind : uint8_t {
        Unknown, Number, Flag,       // id: the bits of a float constant; 0 or 1
        Sum,                         // terms: local variables, as they are when the block starts
        Max, Inverse, Scaled,        // max(|axes[0]|, ...), 1 / that, terms * Inverse
        Coordinate,                  // terms: the ids of the four components
        Tap, TapSum, Average,        // terms: indices of taps; Average: TapSum / 16
        Layer, Depth,                // id: a local variable, or with Computed the instruction that gives it
        Map,                         // id: the shadow map
    } kind = Unknown;
    enum Mode : uint8_t { Plain = 0, Converted = 1, AtMostOne = 1, Computed = 2 };   // Converted: int to float; AtMostOne: min(x, 1)
    uint32_t id = 0;
    uint8_t mode = Plain;
    Chain terms{};
    std::vector<Chain> axes{};       // sorted

    bool same_source(const Value& o) const { return kind == o.kind && id == o.id && mode == o.mode; }
};

struct Tap {
    uint32_t map = 0;
    Chain axis[3];                   // x, y, z
    Value layer, depth;
};

// A variable the block leaves a value in: which one, and the tap (column i, row j) it belongs to.
struct Exit {
    enum What : uint8_t { Average, Layer, X, Y, Z, Inverse, ScaledX, ScaledY, ScaledZ, Tap, TapSum };
    uint32_t var = 0;
    What what = Average;
    size_t i = 0, j = 0;
    bool in_loop() const { return what != Average && what != Layer; }
    bool same_value(const Exit& o) const { return what == o.what && i == o.i && j == o.j; }
};

struct Taps {
    const Module& m;
    int block;
    std::unordered_map<uint32_t, Value> values;      // by id
    std::map<uint32_t, Value> stored;                // local variable -> the value the block leaves in it
    std::set<uint32_t> read_first;                   // local variables read before the block stores to them
    std::vector<Tap> taps;                           // in the order of the module, after match_grid row by row
    uint32_t x0 = 0, dx = 0, y0 = 0, dy = 0, z0 = 0, dzu = 0, dzv = 0;
    std::vector<size_t> layer_code, depth_code;      // the instructions that compute them, when Computed
    std::vector<Exit> exits;

    Taps(const Module& module, int b) : m(module), block(b) {}
    const Graph::Block& range() const { return m.graph.blocks[block]; }
    bool match() { return has_tap_counts() && !escapes() && evaluate() && match_sources() && match_grid() && match_exits(); }
    Words rewrite(Edit& edit) const;

  private:
    bool has_tap_counts() const;
    bool escapes() const;
    bool evaluate();
    Value value_of(uint32_t x) const;
    Value load(uint32_t variable);
    Value compute(size_t i);
    Value compute_glsl(size_t i) const;
    Value sample(size_t i);
    bool match_sources();
    bool match_grid();
    bool match_exits();
    bool find_exit(const Value& value, Exit& exit) const;
};

bool Taps::has_tap_counts() const {
    if (!m.graph.reachable[block] || m.last_op(block) != OpBranch) return false;
    size_t samples = 0, divisions = 0;
    for (size_t i = range().beg + 1; i < range().end; ++i) {
        const uint32_t op = m.insts[i].op;
        if (op == OpLoopMerge || op == OpSelectionMerge) return false;
        samples += op == OpImageSampleDrefImplicitLod;
        divisions += op == OpFDiv;
    }
    return samples == TapCount && divisions == TapCount;
}

bool Taps::escapes() const {
    for (size_t b = 0; b < m.graph.blocks.size(); ++b) {
        if (int(b) == block) continue;
        for (size_t i = m.graph.blocks[b].beg + 1; i < m.graph.blocks[b].end; ++i) {
            const auto [at, op, len] = m.insts[i];
            for (uint32_t k = has_result(op) ? 3 : 1; k < len; ++k)
                if (op != OpVariable && is_id(op, len, k) && m.id(m.in[at + k]).block == block) return true;
        }
    }
    return false;
}

bool Taps::evaluate() {
    for (size_t i = range().beg + 1; i + 1 < range().end; ++i) {
        const uint32_t* w = m.words(i);
        const uint32_t op = m.insts[i].op;
        if (op == OpStore) {
            if (m.insts[i].len != 3 || !m.local(w[1])) return false;
            stored[w[1]] = value_of(w[2]);
            continue;
        }
        if (!is_pure(op) || (op == OpExtInst && (m.insts[i].len < 5 || w[4] == GlslModf || w[4] == GlslFrexp))) return false;   // those two write
        const Value value = compute(i);
        if (op == OpImageSampleDrefImplicitLod && value.kind != Value::Tap) return false;
        if (value.kind != Value::Unknown) values[w[2]] = value;
    }
    return taps.size() == TapCount;
}

Value Taps::value_of(uint32_t x) const {
    if (const auto it = values.find(x); it != values.end()) return it->second;
    if (m.op(x) == OpConstantTrue || m.op(x) == OpConstantFalse) return {.kind = Value::Flag, .id = m.op(x) == OpConstantTrue};
    if (m.op(x) == OpConstant && m.def(x)[1] == m.float_type) return {.kind = Value::Number, .id = m.def(x)[3]};
    return {};
}

Value Taps::load(uint32_t variable) {
    if (const uint32_t sampled = m.pointee(variable, StorageUniformConstant); m.op(sampled) == OpTypeSampledImage) {
        const uint32_t image = m.def(sampled)[2];
        if (m.op(image) == OpTypeImage && m.def(image)[3] == DimCube && m.def(image)[4] == 1) return {.kind = Value::Map, .id = variable};
        return {};
    }
    const Local* local = m.local(variable);
    if (!local) return {};
    if (const auto it = stored.find(variable); it != stored.end()) return it->second;
    read_first.insert(variable);
    if (local->type == m.float_type) return {.kind = Value::Sum, .terms = {variable}};
    if (local->type == m.int_type || local->type == m.uint_type) return {.kind = Value::Layer, .id = variable};
    return {};
}

Value Taps::compute(size_t i) {
    const uint32_t* w = m.words(i);
    const auto [at, op, len] = m.insts[i];
    switch (op) {
        case OpLoad: return len == 4 ? load(w[3]) : Value{};
        case OpCopyObject: case OpBitcast: return value_of(w[3]);
        case OpImageSampleDrefImplicitLod: return len == 6 || (len == 7 && !w[6]) ? sample(i) : Value{};
        case OpCompositeConstruct:
            return len == 7 && w[1] == m.vec4_type ? Value{.kind = Value::Coordinate, .terms = {w[3], w[4], w[5], w[6]}} : Value{};
        case OpLogicalNot: {
            Value a = value_of(w[3]);
            a.id ^= 1;
            return a.kind == Value::Flag ? a : Value{};
        }
        case OpSelect: {
            const Value condition = value_of(w[3]);
            return condition.kind == Value::Flag ? value_of(condition.id ? w[4] : w[5]) : Value{};
        }
        default: break;
    }
    if (op == OpExtInst) return compute_glsl(i);
    if (w[1] != m.float_type) return {};
    if (op == OpConvertSToF) {
        Value a = value_of(w[3]);
        if (a.kind != Value::Layer || (a.mode & Value::Converted)) return {};
        a.mode |= Value::Converted;
        return a;
    }
    if (op != OpFAdd && op != OpFMul && op != OpFDiv) return {};
    Value a = value_of(w[3]), b = value_of(w[4]);
    if (op == OpFDiv) {
        if (a.kind != Value::Number || a.id != FloatOne || b.kind != Value::Max || b.axes.size() != 3) return {};
        b.kind = Value::Inverse;
        return b;
    }
    if (op == OpFMul) {
        if (a.kind == Value::Inverse || a.kind == Value::Number) std::swap(a, b);
        if (a.kind == Value::Sum && b.kind == Value::Inverse) return {.kind = Value::Scaled, .terms = a.terms, .axes = b.axes};
        if (a.kind != Value::TapSum || a.terms.size() != TapCount || b.kind != Value::Number || b.id != FloatSixteenth) return {};
        a.kind = Value::Average;
        return a;
    }
    const auto is_taps = [](const Value& v) { return v.kind == Value::Tap || v.kind == Value::TapSum; };
    Value sum{.kind = is_taps(a) ? Value::TapSum : Value::Sum};
    if (is_taps(a) ? is_taps(b) : a.kind == Value::Sum && b.kind == Value::Sum) sum.terms = chain_add(a.terms, b.terms);
    return sum.terms.empty() ? Value{} : sum;
}

Value Taps::compute_glsl(size_t i) const {
    const uint32_t* w = m.words(i);
    if (m.is_glsl(i, GlslUClamp, 3) && w[1] == m.uint_type) return {.kind = Value::Layer, .id = w[2], .mode = Value::Computed};
    if (w[1] != m.float_type) return {};
    if (m.is_glsl(i, GlslFAbs, 1)) {
        const Value a = value_of(w[5]);
        return a.kind == Value::Sum ? Value{.kind = Value::Max, .axes = {a.terms}} : Value{};
    }
    if (m.is_glsl(i, GlslFMax, 2)) {
        Value a = value_of(w[5]);
        const Value b = value_of(w[6]);
        if (a.kind != Value::Max || b.kind != Value::Max || a.axes.size() + b.axes.size() > 3) return {};
        a.axes.insert(a.axes.end(), b.axes.begin(), b.axes.end());
        std::sort(a.axes.begin(), a.axes.end());
        return a;
    }
    if (m.is_glsl(i, GlslFMin, 2)) {
        Value a = value_of(w[5]), b = value_of(w[6]);
        const auto is_one = [](const Value& v) { return v.kind == Value::Number && v.id == FloatOne; };
        if (is_one(a)) std::swap(a, b);
        if (!is_one(b)) return {};
        if (a.kind == Value::Sum && a.terms.size() == 1) return {.kind = Value::Depth, .id = a.terms[0], .mode = Value::AtMostOne};
        return {.kind = Value::Depth, .id = w[2], .mode = Value::Computed};
    }
    return {};
}

Value Taps::sample(size_t i) {
    const uint32_t* w = m.words(i);
    const Value map = value_of(w[3]), coordinate = value_of(w[4]);
    if (map.kind != Value::Map || coordinate.kind != Value::Coordinate) return {};
    Tap tap{.map = map.id, .axis = {}, .layer = value_of(coordinate.terms[3]), .depth = value_of(w[5])};
    if (tap.depth.kind == Value::Sum && tap.depth.terms.size() == 1) tap.depth = {.kind = Value::Depth, .id = tap.depth.terms[0]};
    if (tap.layer.kind != Value::Layer || !(tap.layer.mode & Value::Converted) || tap.depth.kind != Value::Depth) return {};
    std::vector<Chain> all;
    for (int k = 0; k < 3; ++k) all.push_back(tap.axis[k] = value_of(coordinate.terms[k]).terms);
    std::sort(all.begin(), all.end());
    for (int k = 0; k < 3; ++k) {                    // each divided by the largest of these three
        const Value scaled = value_of(coordinate.terms[k]);
        if (scaled.kind != Value::Scaled || scaled.axes != all) return {};
    }
    taps.push_back(std::move(tap));
    return {.kind = Value::Tap, .terms = {uint32_t(taps.size() - 1)}};
}

bool Taps::match_sources() {
    const Tap& first = taps[0];
    for (const Tap& t : taps)
        if (t.map != first.map || !t.layer.same_source(first.layer) || !t.depth.same_source(first.depth)) return false;
    const auto readable = [this](uint32_t var) { return !stored.count(var); };
    const auto allowed = [this](size_t i) {
        switch (m.insts[i].op) {
            case OpAccessChain: case OpConvertFToU: case OpConvertSToF: case OpConvertUToF: case OpBitcast: case OpFNegate: case OpIAdd:
            case OpFAdd: case OpFMul: case OpFDiv: case OpShiftRightLogical: case OpShiftLeftLogical: case OpBitwiseOr: case OpBitwiseXor:
            case OpBitwiseAnd: case OpCompositeExtract: return true;
            case OpExtInst: break;
            default: return false;
        }
        const uint32_t which = m.words(i)[4];
        return m.words(i)[3] == m.glsl && (which == GlslRoundEven || which == GlslFAbs || which == GlslSqrt || which == GlslFMin ||
                                           which == GlslFMax || which == GlslFClamp || which == GlslUClamp || which == GlslFma);
    };
    return (!(first.depth.mode & Value::Computed) || m.slice(first.depth.id, block, readable, allowed, depth_code)) &&
           (!(first.layer.mode & Value::Computed) || m.slice(first.layer.id, block, readable, allowed, layer_code));
}

// Puts the taps in grid order (a coordinate's number of additions is its place) and checks every coordinate against the grid.
bool Taps::match_grid() {
    std::vector<Tap> grid(TapCount);
    Chain order(TapCount, 0);                        // order[place] = the tap's old index
    for (size_t t = 0; t < TapCount; ++t) {
        const size_t i = taps[t].axis[0].size() - 1, j = taps[t].axis[1].size() - 1;
        if (i >= Grid || j >= Grid || grid[j * Grid + i].map) return false;
        grid[j * Grid + i] = taps[t];
        order[j * Grid + i] = uint32_t(t);
    }
    const Chain &right_x = grid[1].axis[0], &down_y = grid[Grid].axis[1];
    const Chain &corner_z = grid[0].axis[2], &right_z = grid[1].axis[2], &down_z = grid[Grid].axis[2];
    if (corner_z.size() != 1 || right_z.size() != 2 || down_z.size() != 2) return false;
    const auto step = [](const Chain& pair, uint32_t start) { return pair[0] == start ? pair[1] : pair[0]; };
    x0 = grid[0].axis[0][0];
    y0 = grid[0].axis[1][0];
    z0 = corner_z[0];
    dx = step(right_x, x0);
    dy = step(down_y, y0);
    dzu = step(right_z, z0);
    dzv = step(down_z, z0);
    for (size_t j = 0; j < Grid; ++j) {
        for (size_t i = 0; i < Grid; ++i) {
            const Tap& t = grid[j * Grid + i];
            if (t.axis[0] != chain_of(x0, {{dx, i}}) || t.axis[1] != chain_of(y0, {{dy, j}}) || t.axis[2] != chain_of(z0, {{dzv, j}, {dzu, i}}))
                return false;
        }
    }
    // From here on a tap's index is its place: sums of taps are compared with 0 + 1 + 2 + ...
    Chain place(TapCount, 0);
    for (size_t p = 0; p < TapCount; ++p) place[order[p]] = uint32_t(p);
    for (auto& [var, value] : stored) {
        if (value.kind != Value::Tap && value.kind != Value::TapSum && value.kind != Value::Average) continue;
        for (uint32_t& term : value.terms) term = place[term];
        if (value.terms.size() > 1 && value.terms[1] < value.terms[0]) std::swap(value.terms[0], value.terms[1]);
    }
    taps = std::move(grid);
    return true;
}

bool Taps::match_exits() {
    bool has_average = false;
    for (const auto& [var, value] : stored) {
        const Local& local = *m.local(var);
        // Inside a loop the block's next run can read what this one leaves.
        const bool live = (m.graph.loop_depth[block] && read_first.count(var)) ||
                          std::any_of(local.loads.begin(), local.loads.end(), [this](const Site& s) { return s.block != block; });
        if (!live) continue;
        Exit exit{.var = var};
        if ((local.type != m.float_type && local.type != m.int_type && local.type != m.uint_type) || !find_exit(value, exit)) return false;
        has_average |= exit.what == Exit::Average;
        exits.push_back(exit);
    }
    return has_average;
}

bool Taps::find_exit(const Value& value, Exit& exit) const {
    const auto found = [&exit](Exit::What what, size_t i, size_t j) {
        exit.what = what;
        exit.i = i;
        exit.j = j;
        return true;
    };
    if (value.kind == Value::Tap) return found(Exit::Tap, value.terms[0] % Grid, value.terms[0] / Grid);
    if (value.kind == Value::TapSum || value.kind == Value::Average) {
        for (size_t k = 0; k < value.terms.size(); ++k)
            if (value.terms[k] != k) return false;
        const size_t last = value.terms.size() - 1;
        return value.kind == Value::Average ? found(Exit::Average, 0, 0) : found(Exit::TapSum, last % Grid, last / Grid);
    }
    if (value.kind == Value::Layer)
        return value.id == taps[0].layer.id && value.mode == (taps[0].layer.mode & Value::Computed) && found(Exit::Layer, 0, 0);
    if (value.kind == Value::Sum) {                  // x is the same in every row: the last one will do; y in every column
        for (size_t i = 0; i < Grid; ++i)
            if (value.terms == taps[i].axis[0]) return found(Exit::X, i, Grid - 1);
        for (size_t j = 0; j < Grid; ++j)
            if (value.terms == taps[j * Grid].axis[1]) return found(Exit::Y, 0, j);
    }
    for (size_t p = 0; p < TapCount; ++p) {
        const Chain* axis = taps[p].axis;
        const size_t i = p % Grid, j = p / Grid;
        if (value.kind == Value::Sum && value.terms == axis[2]) return found(Exit::Z, i, j);
        if (value.kind != Value::Inverse && value.kind != Value::Scaled) continue;
        std::vector<Chain> all(axis, axis + 3);
        std::sort(all.begin(), all.end());
        if (value.axes != all) continue;
        if (value.kind == Value::Inverse) return found(Exit::Inverse, i, j);
        for (int k = 0; k < 3; ++k)
            if (value.terms == axis[k]) return found(Exit::What(Exit::ScaledX + k), i, j);
    }
    return false;
}

// The block's new code: the loads and the loop's header, body, continue block and merge block.
Words Taps::rewrite(Edit& edit) const {
    const uint32_t f = m.float_type, before = range().id;
    const uint32_t row_number[Grid] = {edit.constant(m.int_type, 0), edit.constant(m.int_type, 1), edit.constant(m.int_type, 2),
                                       edit.constant(m.int_type, 3)};
    const uint32_t rows = edit.constant(m.int_type, Grid);
    const uint32_t zero = edit.constant(f, FloatZero), one = edit.constant(f, FloatOne), sixteenth = edit.constant(f, FloatSixteenth);
    const uint32_t header = edit.new_id(), body = edit.new_id(), next_row = edit.new_id(), merge = edit.new_id();
    Code code{edit, {}};

    code.raw(OpLabel, {before});
    const uint32_t x_start = code.load(f, x0), x_step = code.load(f, dx), y_start = code.load(f, y0), y_step = code.load(f, dy);
    const uint32_t z_start = code.load(f, z0), z_step_right = code.load(f, dzu), z_step_down = code.load(f, dzv);
    const Value &depth_from = taps[0].depth, &layer_from = taps[0].layer;
    const bool depth_computed = depth_from.mode & Value::Computed, layer_computed = layer_from.mode & Value::Computed;
    uint32_t depth = depth_computed ? code.copy(depth_code, depth_from.id) : code.load(f, depth_from.id);
    if (depth_from.mode == Value::AtMostOne) depth = code.glsl(GlslFMin, f, {depth, one});
    const uint32_t layer_type = layer_computed ? m.uint_type : m.local(layer_from.id)->type;
    const uint32_t layer = layer_computed ? code.copy(layer_code, layer_from.id) : code.load(layer_type, layer_from.id);
    const uint32_t layer_float = code.add(OpConvertSToF, f, {code.add(OpBitcast, m.int_type, {layer})});
    code.raw(OpBranch, {header});

    // A value of an earlier row that is read later goes around the loop: `held` at the start of a row, `held_next` at its end.
    struct Kept { Exit exit; uint32_t held, held_next; };
    const uint32_t row = edit.new_id(), y = edit.new_id(), z = edit.new_id(), sum = edit.new_id();
    const uint32_t row_next = edit.new_id(), y_next = edit.new_id(), z_next = edit.new_id();
    std::vector<Kept> kept;
    for (const Exit& e : exits) {
        if (!e.in_loop() || std::any_of(kept.begin(), kept.end(), [&e](const Kept& k) { return k.exit.same_value(e); })) continue;
        kept.push_back({e, 0, 0});
        if (e.j == Grid - 1) continue;
        kept.back().held = edit.new_id();
        kept.back().held_next = edit.new_id();
    }
    const uint32_t sum_next = edit.new_id();
    const auto phi = [&](uint32_t type, uint32_t result, uint32_t start, uint32_t next) {
        code.raw(OpPhi, {type, result, start, before, next, next_row});
    };
    code.raw(OpLabel, {header});
    phi(m.int_type, row, row_number[0], row_next);
    phi(f, y, y_start, y_next);
    phi(f, z, z_start, z_next);
    phi(f, sum, zero, sum_next);
    for (const Kept& k : kept)
        if (k.held) phi(f, k.held, zero, k.held_next);
    code.raw(OpLoopMerge, {merge, next_row, 2});     // 2: DontUnroll
    code.raw(OpBranch, {body});

    code.raw(OpLabel, {body});
    const uint32_t y_abs = code.glsl(GlslFAbs, f, {y});
    uint32_t value[Exit::TapSum + 1][Grid] = {};     // what an Exit can name in this row
    value[Exit::X][0] = x_start;
    value[Exit::Z][0] = z;
    for (size_t i = 1; i < Grid; ++i) {
        value[Exit::X][i] = code.exact(OpFAdd, f, {value[Exit::X][i - 1], x_step});
        value[Exit::Z][i] = code.exact(OpFAdd, f, {value[Exit::Z][i - 1], z_step_right});
    }
    const uint32_t map_type = m.pointee(taps[0].map, StorageUniformConstant);
    for (size_t i = 0; i < Grid; ++i) {
        value[Exit::Y][i] = y;
        const uint32_t x_abs = code.glsl(GlslFAbs, f, {value[Exit::X][i]}), z_abs = code.glsl(GlslFAbs, f, {value[Exit::Z][i]});
        const uint32_t xy_max = code.glsl(GlslFMax, f, {x_abs, y_abs}), largest = code.glsl(GlslFMax, f, {z_abs, xy_max});
        const uint32_t inverse = value[Exit::Inverse][i] = code.exact(OpFDiv, f, {one, largest});
        for (int k = 0; k < 3; ++k) value[Exit::ScaledX + k][i] = code.exact(OpFMul, f, {value[Exit::X + k][i], inverse});
        const uint32_t map = code.load(map_type, taps[0].map);
        const uint32_t coordinate = code.add(OpCompositeConstruct, m.vec4_type,
                                             {value[Exit::ScaledX][i], value[Exit::ScaledY][i], value[Exit::ScaledZ][i], layer_float});
        value[Exit::Tap][i] = code.add(OpImageSampleDrefImplicitLod, f, {map, coordinate, depth});
    }
    const uint32_t first_row = code.add(OpIEqual, m.bool_type, {row, row_number[0]});
    const uint32_t added = code.exact(OpFAdd, f, {sum, value[Exit::Tap][0]});
    value[Exit::TapSum][0] = code.add(OpSelect, f, {first_row, value[Exit::Tap][0], added});   // not 0 + tap: that turns -0 into +0
    for (size_t i = 1; i + 1 < Grid; ++i) value[Exit::TapSum][i] = code.exact(OpFAdd, f, {value[Exit::TapSum][i - 1], value[Exit::Tap][i]});
    value[Exit::TapSum][Grid - 1] = sum_next;
    code.raw(OpFAdd, {f, sum_next, value[Exit::TapSum][Grid - 2], value[Exit::Tap][Grid - 1]});
    edit.no_contraction(sum_next);
    for (const Kept& k : kept) {
        if (!k.held) continue;
        const uint32_t its_row = code.add(OpIEqual, m.bool_type, {row, row_number[k.exit.j]});
        code.raw(OpSelect, {f, k.held_next, its_row, value[k.exit.what][k.exit.i], k.held});
    }
    code.raw(OpBranch, {next_row});

    code.raw(OpLabel, {next_row});
    code.raw(OpIAdd, {m.int_type, row_next, row, row_number[1]});
    code.raw(OpFAdd, {f, y_next, y, y_step});
    edit.no_contraction(y_next);
    code.raw(OpFAdd, {f, z_next, z, z_step_down});
    edit.no_contraction(z_next);
    const uint32_t again = code.add(OpSLessThan, m.bool_type, {row_next, rows});
    code.raw(OpBranchConditional, {again, header, merge});

    code.raw(OpLabel, {merge});
    const uint32_t average = code.exact(OpFMul, f, {sum_next, sixteenth});
    for (const Exit& e : exits) {
        uint32_t result = e.what == Exit::Average ? average : layer;
        if (e.in_loop()) {
            const Kept& k = *std::find_if(kept.begin(), kept.end(), [&e](const Kept& c) { return c.exit.same_value(e); });
            result = k.held ? k.held_next : value[e.what][e.i];
        }
        const uint32_t type = m.local(e.var)->type;
        if (type != (e.what == Exit::Layer ? layer_type : f)) result = code.add(OpBitcast, type, {result});
        code.raw(OpStore, {e.var, result});
    }
    code.raw(OpBranch, {m.words(range().end - 1)[1]});
    edit.phi_parent[before] = merge;
    return code.words;
}

bool reroll_taps(const Words& in, Words& out) {
    Module m(in);
    if (!m.parse(true) || !m.glsl || !m.float_type || !m.int_type || !m.bool_type || !m.vec4_type) return false;
    std::vector<Taps> found;
    for (size_t b = 0; b < m.graph.blocks.size(); ++b)
        if (Taps taps(m, int(b)); taps.match()) found.push_back(std::move(taps));
    if (found.empty()) return false;
    Edit edit(m);
    for (const Taps& taps : found) {
        edit.before[taps.range().beg] = taps.rewrite(edit);
        for (size_t i = taps.range().beg; i < taps.range().end; ++i) edit.drop(i);
    }
    out = edit.finish();
    return true;
}

}  // namespace

bool spirv_frag_shadow_loops(const std::vector<uint32_t>& in, std::vector<uint32_t>& out) {
    Words fewer, rerolled;
    const bool dropped = drop_repeated_min(in, fewer);
    if (reroll_taps(dropped ? fewer : in, rerolled)) out = std::move(rerolled);
    else if (dropped) out = std::move(fewer);
    else return false;
    return true;
}

}  // namespace nxrt::nvn::be::gpu
