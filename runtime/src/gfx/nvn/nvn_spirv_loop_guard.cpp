// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
// spirv_limit_count (declaration in nvn_spirv_patch.h): a compute shader's loop count, read from a uniform block,
// is compared as min(count, limit), so a garbage count cannot keep the GPU busy past the driver's time-out.
//
//     count = bitcast(load(count_var[0][word / 4][word % 4]))    as the translator writes it
//     limited = min(count, limit)                                added behind it; signed or unsigned as the count is
//
// limit is the fixed cap, or min(cap, items in the table), computed once at the start of the function.
#include "nvn_spirv_patch.h"

#include "nvn_spirv_graph.h"

#include <algorithm>
#include <cstring>

namespace nxrt::nvn::be::gpu {
namespace {

using spv::head;
using spv::Inst;
using spv::Words;

// Chosen, not measured: 512 times the walk of about 8 items seen in play, and short enough that a garbage count should stay far from a
// time-out of seconds.
constexpr uint32_t kCountCap = 4096;

enum : uint32_t {
    OpFunctionParameter = 55, OpImageQuerySize = 104, OpSDiv = 135, OpSLessThanEqual = 179,
    CapabilityImageQuery = 50, DimBuffer = 5, GlslUMin = 38, GlslSMin = 39,
};

bool contains(const Words& ids, uint32_t id) { return std::find(ids.begin(), ids.end(), id) != ids.end(); }

struct Declarations {
    const Words& in;
    Words at;                              // id -> word index of its declaration, 0: none this pass looks at
    Words count_names, table_names;        // ids with the two debug names (a block's type may carry its variable's)
    uint32_t glsl = 0, int_type = 0, table = 0;
    size_t first_function = 0;
    bool image_query = false;

    Declarations(const Words& words, const std::vector<Inst>& insts, const SpvCountLimit& limit);
    // The words of id's declaration when it is this instruction with at least len words, else null.
    const uint32_t* find(uint32_t id, uint32_t op, uint32_t len) const {
        if (id >= at.size() || !at[id]) return nullptr;
        const uint32_t* w = &in[at[id]];
        return (w[0] & 0xffffu) == op && (w[0] >> 16) >= len ? w : nullptr;
    }
    const uint32_t* int32(uint32_t type) const {
        const uint32_t* w = find(type, spv::OpTypeInt, 4);
        return w && w[2] == 32 ? w : nullptr;
    }
    bool is_constant(uint32_t id, uint32_t value) const {
        const uint32_t* w = find(id, spv::OpConstant, 4);
        return w && w[3] == value && int32(w[1]);
    }
    bool is_count_chain(const uint32_t* w, uint32_t len, uint32_t word) const {   // of an access chain
        return len == 7 && contains(count_names, w[3]) && find(w[3], spv::OpVariable, 4) && is_constant(w[4], 0) && is_constant(w[5], word / 4) &&
               is_constant(w[6], word % 4);
    }
};

Declarations::Declarations(const Words& words, const std::vector<Inst>& insts, const SpvCountLimit& limit) : in(words), at(words[3]) {
    const auto declare = [&](uint32_t id, const Inst& n) { if (id < at.size()) at[id] = static_cast<uint32_t>(n.at); };
    for (const Inst& n : insts) {
        const uint32_t* w = &in[n.at];
        const auto text = [&](const char* s) {   // the string from word 2 is s
            const size_t bytes = std::strlen(s) + 1;
            return n.len > 2 && bytes <= (n.len - 2) * sizeof(uint32_t) && std::memcmp(w + 2, s, bytes) == 0;
        };
        switch (n.op) {
            case spv::OpCapability: image_query |= n.len > 1 && w[1] == CapabilityImageQuery; break;
            case spv::OpExtInstImport: if (text("GLSL.std.450")) glsl = w[1]; break;
            case spv::OpName:
                if (text(limit.count_var)) count_names.push_back(w[1]);
                else if (limit.table_var && text(limit.table_var)) table_names.push_back(w[1]);
                break;
            case spv::OpTypeInt:
                if (n.len == 4 && w[2] == 32 && w[3] == 1) int_type = w[1];
                [[fallthrough]];
            case spv::OpTypeImage: case spv::OpTypeSampledImage: case spv::OpTypePointer:
                if (n.len > 1) declare(w[1], n);
                break;
            case spv::OpConstant: if (n.len > 2) declare(w[2], n); break;
            case spv::OpVariable:
                if (n.len > 2) declare(w[2], n);
                if (n.len > 2 && contains(table_names, w[2])) table = w[2];
                break;
            case spv::OpFunction: first_function = n.at; return;
            default: break;
        }
    }
}

struct Count {
    uint32_t id, type;
    bool is_signed;
    size_t entry, behind;            // where its function's first block starts to compute; the word behind the bitcast
    uint32_t limited = 0;            // the id of min(count, limit)
    bool compared = false;
};
struct Use { size_t at, count; };    // an operand word, an index into counts
struct Insertion { size_t at; Words words; };

}  // namespace

int spirv_limit_count(const std::vector<uint32_t>& in, const SpvCountLimit& limit, bool by_table, std::vector<uint32_t>& out) {
    if (!limit.count_var || !limit.stride) return 0;
    std::vector<Inst> insts;
    if (!spv::decode(in, insts) || in[3] > spv::MaxBound) return 0;
    const Declarations d(in, insts, limit);
    if (d.count_names.empty() || !d.glsl || !d.int_type || !d.first_function) return 0;

    uint32_t sampled_type = 0, image_type = 0;
    if (by_table && limit.table_var) {
        const uint32_t* v = d.find(d.table, spv::OpVariable, 4);
        const uint32_t* p = v && v[3] == spv::StorageUniformConstant ? d.find(v[1], spv::OpTypePointer, 4) : nullptr;
        const uint32_t* s = p ? d.find(p[3], spv::OpTypeSampledImage, 3) : nullptr;
        const uint32_t* i = s ? d.find(s[2], spv::OpTypeImage, 9) : nullptr;
        if (!i || i[3] != DimBuffer) return 0;
        sampled_type = p[3];
        image_type = s[2];
    }

    // the counts and the comparisons that use them; a value is always defined at an earlier word than these uses
    Words chains, loads;
    std::vector<Count> counts;
    std::vector<Use> uses;
    size_t entry = 0;
    int compares = 0;
    for (const Inst& n : insts) {
        if (n.at < d.first_function) continue;
        const uint32_t* w = &in[n.at];
        switch (n.op) {
            case spv::OpFunction: entry = 0; continue;
            case OpFunctionParameter: case spv::OpLabel: case spv::OpVariable: case spv::OpLine: case spv::OpNoLine: continue;
            default: break;
        }
        if (!entry) entry = n.at;
        if (n.op == spv::OpAccessChain || n.op == spv::OpInBoundsAccessChain) {
            if (d.is_count_chain(w, n.len, limit.word)) chains.push_back(w[2]);
        } else if (n.op == spv::OpLoad && n.len >= 4) {
            if (contains(chains, w[3])) loads.push_back(w[2]);
        } else if (n.op == spv::OpBitcast && n.len == 4 && contains(loads, w[3])) {
            if (const uint32_t* t = d.int32(w[1])) counts.push_back({w[2], w[1], t[3] != 0, entry, n.at + n.len});
        } else if (n.op >= spv::OpIEqual && n.op <= OpSLessThanEqual && n.len == 5) {
            const size_t before = uses.size();
            for (size_t k = 3; k < 5; ++k)
                for (size_t c = 0; c < counts.size(); ++c)
                    if (counts[c].id == w[k]) uses.push_back({n.at + k, c}), counts[c].compared = true;
            compares += uses.size() != before;
        }
    }
    if (!compares) return 0;

    // the new instructions, in word order
    uint32_t bound = in[3];
    std::vector<Insertion> added;
    if (image_type && !d.image_query) added.push_back({5, {head(spv::OpCapability, 2), CapabilityImageQuery}});
    added.push_back({d.first_function, {}});
    const auto constant = [&, constants = added.size() - 1](uint32_t value) {
        Words& w = added[constants].words;
        w.insert(w.end(), {head(spv::OpConstant, 4), d.int_type, bound, value});
        return bound++;
    };
    const uint32_t cap = constant(kCountCap);
    // Signed arithmetic throughout: the signed type is there, and textureSize is signed. A stride past 2^30 gives the same item count as 2^30
    // and would overflow the rounding.
    const uint32_t stride = std::min(limit.stride, 1u << 30);
    const bool divide = image_type && stride > 1;
    const uint32_t round_up = divide ? constant(stride - 1) : 0, divisor = divide ? constant(stride) : 0;
    uint32_t most = cap;             // the limit in the function at hand
    size_t query_at = 0;
    for (Count& c : counts) {
        if (!c.compared) continue;
        if (image_type && c.entry != query_at) {
            query_at = c.entry;
            const uint32_t table = bound++, image = bound++;
            uint32_t items = bound++;
            Words w = {head(spv::OpLoad, 4), sampled_type, table, d.table, head(spv::OpImage, 4), image_type, image, table,
                       head(OpImageQuerySize, 4), d.int_type, items, image};
            if (divide) {
                const uint32_t sum = bound++, quotient = bound++;
                w.insert(w.end(), {head(spv::OpIAdd, 5), d.int_type, sum, items, round_up, head(OpSDiv, 5), d.int_type, quotient, sum, divisor});
                items = quotient;
            }
            most = bound++;
            w.insert(w.end(), {head(spv::OpExtInst, 7), d.int_type, most, d.glsl, GlslSMin, items, cap});
            added.push_back({c.entry, std::move(w)});
        }
        Words w;
        uint32_t typed = most;
        if (!c.is_signed) {
            typed = bound++;
            w = {head(spv::OpBitcast, 4), c.type, typed, most};
        }
        c.limited = bound++;
        w.insert(w.end(), {head(spv::OpExtInst, 7), c.type, c.limited, d.glsl, c.is_signed ? GlslSMin : GlslUMin, c.id, typed});
        added.push_back({c.behind, std::move(w)});
    }

    out = in;
    out[3] = bound;
    for (const Use& u : uses) out[u.at] = counts[u.count].limited;
    for (auto it = added.rbegin(); it != added.rend(); ++it)   // from the back: the places in front stay where they are
        out.insert(out.begin() + static_cast<std::ptrdiff_t>(it->at), it->words.begin(), it->words.end());
    return compares;
}

}  // namespace nxrt::nvn::be::gpu
