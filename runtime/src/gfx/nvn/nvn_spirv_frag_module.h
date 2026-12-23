// SPDX-License-Identifier: GPL-3.0-or-later
// What the shadow map rewrites (nvn_spirv_frag_min.cpp, nvn_spirv_frag_shadow.cpp) share: the facts of a fragment
// module they look up, and the list of changes that gives the new module.
#pragma once

#include "nvn_spirv_graph.h"

#include <functional>
#include <initializer_list>
#include <map>
#include <unordered_map>
#include <utility>
#include <vector>

namespace nxrt::nvn::be::gpu::shadow {

using spv::Inst;
using spv::Words;

enum : uint32_t {
    GlslRoundEven = 2, GlslFAbs = 4, GlslSqrt = 31, GlslModf = 35, GlslFMin = 37, GlslFMax = 40, GlslFClamp = 43, GlslUClamp = 44, GlslFma = 50, GlslFrexp = 51,
};
enum : uint32_t {          // 32-bit float constants by their bits
    FloatZero = 0, FloatOne = 0x3f800000u, FloatSixteenth = 0x3d800000u,
};

struct Site { int block; size_t inst; };

// A variable of the function that is only ever loaded and stored whole.
struct Local {
    uint32_t type = 0;
    std::vector<Site> loads, stores;
};

struct Id {
    size_t inst = 0;                 // where it is defined
    int block = -1;                  // in which block, -1: outside the function
    uint32_t uses = 0;               // operands in the function that name it
    bool loose = false;              // RelaxedPrecision, Volatile, Coherent or NonUniform: not a value to reason about
    bool no_contraction = false, block_struct = false;
};

struct Module {
    const Words& in;
    uint32_t bound = 0, glsl = 0;
    uint32_t bool_type = 0, int_type = 0, uint_type = 0, float_type = 0, vec2_type = 0, vec4_type = 0;   // 32-bit ones; 0: not declared
    size_t first_type = 0, first_function = 0;
    std::vector<Inst> insts;
    std::vector<Id> ids;                             // ids[0] stays blank and stands for every id out of range
    std::unordered_map<uint32_t, Local> locals;
    spv::Graph graph;                                // of the fragment entry point

    explicit Module(const Words& words) : in(words) {}
    bool parse(bool loops);                          // false: not a fragment module, or malformed

    const uint32_t* words(size_t inst) const { return &in[insts[inst].at]; }
    const Id& id(uint32_t x) const { return ids[x < bound ? x : 0]; }
    uint32_t op(uint32_t x) const { return insts[id(x).inst].op; }        // of the defining instruction
    const uint32_t* def(uint32_t x) const { return words(id(x).inst); }   // its words: look at op(x) first
    const Local* local(uint32_t x) const { const auto it = locals.find(x); return it == locals.end() ? nullptr : &it->second; }
    int block_at(uint32_t label) const { return label < bound ? graph.block_of[label] : -1; }
    uint32_t last_op(int block) const { return insts[graph.blocks[block].end - 1].op; }

    bool is_glsl(size_t inst, uint32_t which, uint32_t operands) const;   // operands start at word 5
    bool is_float(uint32_t x, uint32_t bits) const;                       // the 32-bit float constant with these bits
    bool is_int(uint32_t x) const;                                        // a 32-bit integer constant; its value is def(x)[3]
    uint32_t pointee(uint32_t variable, uint32_t storage) const;          // 0: not a plain variable of that storage class
    bool is_uniform_block(uint32_t x) const;

    // The instructions of `block` that compute `root`, in order. Leaves are constants, uniform blocks and the locals `readable` accepts;
    // `allowed` picks the operations (by instruction index). False when something else is needed.
    bool slice(uint32_t root, int block, const std::function<bool(uint32_t)>& readable, const std::function<bool(size_t)>& allowed,
               std::vector<size_t>& out) const;

  private:
    bool read_declarations(size_t& begin, size_t& end);
    void read_function();
};

// The instruction computes a value from its operands and does nothing else that depends on where it runs.
bool is_pure(uint32_t op);

struct Edit {
    const Module& m;
    uint32_t bound;
    std::map<size_t, Words> before;                  // new code by the instruction it goes in front of
    std::vector<uint8_t> gone;                       // instructions left out
    std::map<uint32_t, uint32_t> phi_parent;         // a predecessor's old label -> its new one

    explicit Edit(const Module& module);
    uint32_t new_id() { return bound++; }
    uint32_t constant(uint32_t type, uint32_t value);
    void no_contraction(uint32_t x);
    void drop(size_t inst);                          // with the names and decorations of its result
    Words finish() const;

  private:
    Words decorations_, constants_;
    std::map<std::pair<uint32_t, uint32_t>, uint32_t> known_;   // (type, value) -> constant
    std::vector<uint8_t> gone_id_;
};

// Writes new instructions; every result gets the next free id.
struct Code {
    Edit& edit;
    Words words;

    void raw(uint32_t op, std::initializer_list<uint32_t> operands);
    uint32_t add(uint32_t op, uint32_t type, std::initializer_list<uint32_t> operands);
    uint32_t exact(uint32_t op, uint32_t type, std::initializer_list<uint32_t> operands);   // with NoContraction
    uint32_t glsl(uint32_t which, uint32_t type, std::initializer_list<uint32_t> operands);
    uint32_t load(uint32_t type, uint32_t variable) { return add(spv::OpLoad, type, {variable}); }
    uint32_t copy(const std::vector<size_t>& slice, uint32_t root);   // the copy's id for root
};

// min(b, v) where v is already a minimum that b took part in becomes v (nvn_spirv_frag_min.cpp). False (out untouched): none.
bool drop_repeated_min(const Words& in, Words& out);

}  // namespace nxrt::nvn::be::gpu::shadow
