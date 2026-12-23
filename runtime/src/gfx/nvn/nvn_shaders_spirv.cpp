// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
// reflect_module: what a SPIR-V module declares and uses (SPIR-V specification 1.x, "Binary Form"). One pass over the words collects the
// declarations and marks what the code touches; written_vars walks them once more for modules with storage buffers.
#include "nvn_shaders_parse.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <optional>
#include <tuple>
#include <unordered_map>
#include <unordered_set>

namespace nxrt::nvn::be {

namespace {
enum : uint32_t {   // opcodes
    OpNop = 0, OpName = 5, OpLine = 8, OpExtension = 10, OpExtInstImport = 11, OpMemoryModel = 14, OpEntryPoint = 15, OpExecutionMode = 16,
    OpCapability = 17, OpTypeVoid = 19, OpTypeBool = 20, OpTypeInt = 21, OpTypeFloat = 22, OpTypeVector = 23, OpTypeImage = 25,
    OpTypeSampler = 26, OpTypeSampledImage = 27, OpTypeArray = 28, OpTypeRuntimeArray = 29, OpTypeStruct = 30, OpTypePointer = 32,
    OpConstant = 43, OpSpecConstantOp = 52, OpVariable = 59, OpAccessChain = 65, OpInBoundsAccessChain = 66, OpDecorate = 71,
    OpMemberDecorate = 72, OpGroupMemberDecorate = 75, OpNoLine = 317, OpModuleProcessed = 330, OpDecorateId = 332,
    OpDecorateString = 5632, OpMemberDecorateString = 5633,
};
enum : uint32_t { ClassUniformConstant = 0, ClassInput = 1, ClassUniform = 2, ClassOutput = 3, ClassStorageBuffer = 12 };
enum : uint32_t {
    DecorationBufferBlock = 3, DecorationBuiltIn = 11, DecorationLocation = 30, DecorationComponent = 31, DecorationBinding = 33,
    DecorationDescriptorSet = 34,
};
constexpr uint32_t kMagic = 0x07230203, kModeLocalSize = 17, kDimBuffer = 5;

// The variables of `roots` that some instruction may write through. Memory behind a variable is reached only through a pointer, and
// every pointer into it is the variable's id or the result of an access chain based on one. A variable is left out (never written) only
// when every operand of every code instruction that is one of those ids is the base of an access chain, the pointer of an OpLoad or the
// structure of an OpArrayLength. Any other use counts as a write: stores, atomics, memory copies, call arguments, selects, phis,
// extended instructions, image texel pointers and every instruction this list does not know. A literal operand that happens to equal
// such an id counts too, except at the literal positions of the common instructions listed below: a miss there only loses a
// read-only answer, never gives a wrong one.
std::unordered_set<uint32_t> written_vars(const uint32_t* words, size_t count, const std::vector<uint32_t>& roots) {
    enum : uint32_t {
        OpLine = 8, OpExtInst = 12, OpFunction = 54, OpLoad = 61, OpStore = 62, OpArrayLength = 68, OpVectorShuffle = 79,
        OpCompositeExtract = 81, OpCompositeInsert = 82, OpImageSampleImplicitLod = 87, OpImageRead = 98, OpImageWrite = 99,
        OpLoopMerge = 246, OpSelectionMerge = 247, OpBranchConditional = 250, OpSwitch = 251,
    };
    std::unordered_set<uint32_t> written;
    if (roots.empty()) return written;
    std::unordered_map<uint32_t, uint32_t> root_of;   // pointer id -> its variable
    for (uint32_t v : roots) root_of[v] = v;
    for (bool grew = true; grew;) {                   // a chain's base is defined before it in every valid module: one round, then a check
        grew = false;
        for (size_t i = 5; i < count;) {
            const uint32_t wc = words[i] >> 16, op = words[i] & 0xffff;
            if (wc == 0 || i + wc > count) break;
            const uint32_t* w = words + i + 1;
            if ((op == OpAccessChain || op == OpInBoundsAccessChain) && wc >= 4) {
                const auto it = root_of.find(w[2]);
                if (it != root_of.end()) {
                    const uint32_t var = it->second;
                    if (root_of.emplace(w[1], var).second) grew = true;
                }
            }
            i += wc;
        }
    }
    // operand k of `op` is a literal, not an id
    const auto literal = [](uint32_t op, size_t k) {
        switch (op) {
        case OpExtInst: return k == 3;
        case OpLoad: return k >= 3;
        case OpStore: return k >= 2;
        case OpVectorShuffle: case OpCompositeInsert: return k >= 4;
        case OpCompositeExtract: return k >= 3;
        case OpImageWrite: return k == 3;
        case OpLoopMerge: return k >= 2;
        case OpSelectionMerge: return k == 1;
        case OpBranchConditional: return k >= 3;
        case OpSwitch: return k >= 2 && (k - 2) % 2 == 0;
        case OpFunction: return k == 2;
        default: break;
        }
        if (op >= OpImageSampleImplicitLod && op <= OpImageRead) {   // the image operands mask after the fixed operands
            const uint32_t o = op - OpImageSampleImplicitLod;        // implicit, explicit, dref implicit, dref explicit, 4 x proj, fetch, gather, dref gather, read
            const bool dref = o == 2 || o == 3 || o == 6 || o == 7 || o == 9 || o == 10;
            return k == (dref ? 5u : 4u);
        }
        return false;
    };
    for (size_t i = 5; i < count;) {
        const uint32_t wc = words[i] >> 16, op = words[i] & 0xffff;
        if (wc == 0 || i + wc > count) break;
        const uint32_t* w = words + i + 1;
        const size_t n = wc - 1;
        // names, debug lines, extensions, the entry point's interface, types, constants and decorations use no pointer
        const bool code = !(op <= OpLine || op == 10 || op == 11 || (op >= 14 && op <= 17) || (op >= 19 && op <= 52) || (op >= 71 && op <= 75) ||
                            op == 317 || (op >= 330 && op <= 332));
        for (size_t k = op == OpVariable ? 3 : 0; code && k < n; ++k) {   // a variable: only its initializer is a use
            const auto it = root_of.find(w[k]);
            if (it == root_of.end() || literal(op, k)) continue;
            if ((op == OpAccessChain || op == OpInBoundsAccessChain) && (k == 1 || k == 2)) continue;
            if ((op == OpLoad || op == OpArrayLength) && k == 2) continue;
            written.insert(it->second);
        }
        i += wc;
    }
    return written;
}

constexpr uint32_t kNone = ~0u;
constexpr uint32_t kMaxId = 0x3FFFFF;   // the specification's limit; an id above it (a damaged file) counts as never declared

struct Facts {   // names and decorations of one id
    uint32_t set = kNone, binding = kNone, location = kNone, builtin = kNone, component = 0;
    uint32_t name = 0;   // word index of its OpName
    bool buffer_block = false;
};

void add_once(std::vector<uint32_t>& list, uint32_t v) {
    if (std::find(list.begin(), list.end(), v) == list.end()) list.push_back(v);
}

class Reflector {
public:
    Reflector(const uint32_t* words, size_t count, StageLayout& out) : words_(words), count_(count), out_(out) {}

    // Null when all is well, else the reason.
    const char* run() {
        if (count_ < 5) return "fewer than 5 words";
        if (words_[0] != kMagic) return "wrong magic number";
        ids_.resize(std::min<size_t>({words_[3], count_, size_t{kMaxId} + 1}));
        for (size_t i = 5; i < count_;) {
            const uint32_t length = words_[i] >> 16;
            if (length == 0) return "an instruction of length 0";
            if (length > count_ - i) return "an instruction runs past the end";
            instruction(static_cast<uint32_t>(i), length);
            i += length;
        }
        if (!has_entry_) return "no entry point";
        for (uint32_t at : interface_)
            if (const char* why = add_interface(words_ + at)) return why;
        for (const Resource& r : resources_)
            if (const char* why = add_binding(r)) return why;
        finish();
        return nullptr;
    }

private:
    struct Id {
        uint32_t def = 0;     // word index of the instruction that declares it; 0: none
        uint32_t facts = 0;   // index into facts_; 0: none
    };
    struct Resource {
        uint32_t id, at;
        bool used;
    };
    struct MemberBuiltin {
        uint32_t type, member, builtin;
    };

    Id* id_slot(uint32_t id) {
        if (id > kMaxId) return nullptr;
        if (id >= ids_.size()) ids_.resize(size_t{id} + 1);
        return &ids_[id];
    }
    void declare(uint32_t id, uint32_t at) {
        if (Id* s = id_slot(id)) s->def = at;
    }
    Facts* facts_to_fill(uint32_t id) {
        Id* s = id_slot(id);
        if (!s) return nullptr;
        if (!s->facts) {
            s->facts = static_cast<uint32_t>(facts_.size());
            facts_.emplace_back();
        }
        return &facts_[s->facts];
    }
    const Facts& facts(uint32_t id) const { return facts_[id < ids_.size() ? ids_[id].facts : 0]; }

    // The instruction that declares `id`, or an OpNop.
    const uint32_t* def(uint32_t id) const {
        static constexpr uint32_t kNop[1] = {OpNop};
        const uint32_t at = id < ids_.size() ? ids_[id].def : 0;
        return at ? words_ + at : kNop;
    }
    static uint32_t op(const uint32_t* w) { return w[0] & 0xffff; }
    static bool is_array(const uint32_t* w) { return op(w) == OpTypeArray || op(w) == OpTypeRuntimeArray; }

    std::optional<uint32_t> constant(uint32_t id) const {
        const uint32_t* w = def(id);
        if (op(w) != OpConstant) return std::nullopt;
        return w[3];
    }
    uint32_t array_length(const uint32_t* w) const { return op(w) == OpTypeArray ? constant(w[3]).value_or(1) : 0; }

    // Steps over the arrays around a type; `length` is the product of their lengths. False when the arrays lead back to themselves.
    bool inside_arrays(uint32_t& type, uint32_t& length) const {
        length = 1;
        for (size_t steps = 0; steps < count_; steps++) {
            const uint32_t* w = def(type);
            if (!is_array(w)) return true;
            length *= array_length(w);
            type = w[2];
        }
        return false;
    }

    std::string text(uint32_t at, uint32_t skip) const {   // the string after `skip` words of the instruction at `at`
        const char* s = reinterpret_cast<const char*>(words_ + at + skip);
        return std::string(s, strnlen(s, size_t{(words_[at] >> 16) - skip} * 4));
    }

    StageSide& side(uint32_t storage_class) { return storage_class == ClassInput ? out_.input : out_.output; }

    // ---- the pass over the words ----

    void instruction(uint32_t at, uint32_t length) {
        const uint32_t* w = words_ + at;
        const auto declare_type = [&](uint32_t min_length) {
            if (length >= min_length) declare(w[1], at);
        };
        const uint32_t o = op(w);
        switch (o) {
            case OpName:
                if (length >= 3)
                    if (Facts* f = facts_to_fill(w[1])) f->name = at;
                return;
            case OpEntryPoint:
                if (length >= 4 && !has_entry_) {
                    has_entry_ = true;
                    entry_ = w[2];
                    static constexpr StageKind kModels[] = {StageKind::Vertex, StageKind::TessControl, StageKind::TessEval,
                                                              StageKind::Geometry, StageKind::Fragment, StageKind::Compute};
                    if (w[1] < std::size(kModels)) out_.stage = kModels[w[1]];
                    out_.entry = text(at, 3);
                }
                return;
            case OpExecutionMode:
                if (length >= 6 && has_entry_ && w[1] == entry_ && w[2] == kModeLocalSize) std::copy_n(w + 3, 3, out_.workgroup);
                return;
            case OpTypeBool: case OpTypeSampler: case OpTypeStruct: return declare_type(2);
            case OpTypeFloat: case OpTypeSampledImage: case OpTypeRuntimeArray: return declare_type(3);
            case OpTypeInt: case OpTypeVector: case OpTypeArray: case OpTypePointer: return declare_type(4);
            case OpTypeImage: return declare_type(9);
            case OpConstant:
                if (length >= 4) declare(w[2], at);
                return;
            case OpVariable:
                if (length >= 4) variable(w, at);
                return;
            case OpDecorate: return decorate(w, length);
            case OpMemberDecorate:
                if (length >= 5 && w[3] == DecorationBuiltIn) member_builtins_.push_back({w[1], w[2], w[4]});
                return;
            case OpAccessChain: case OpInBoundsAccessChain:
                if (length >= 5) access_chain(w, length, at);
                break;
            default:
                if (o <= OpLine || o == OpExtension || o == OpExtInstImport || o == OpMemoryModel || o == OpCapability ||
                    (o >= OpTypeVoid && o <= OpSpecConstantOp) || (o >= OpDecorate && o <= OpGroupMemberDecorate) || o == OpNoLine ||
                    (o >= OpModuleProcessed && o <= OpDecorateId) || o == OpDecorateString || o == OpMemberDecorateString)
                    return;
        }
        // Code. Few words pass the filter: nearly all of the time goes into this loop.
        for (uint32_t k = 1; k < length; k++)
            if (filter_[w[k] % filter_.size()]) mark_used(w[k]);
    }

    void variable(const uint32_t* w, uint32_t at) {
        switch (w[3]) {
            case ClassInput: case ClassOutput:
                declare(w[2], at);
                interface_.push_back(at);
                return;
            case ClassUniformConstant: case ClassUniform: case ClassStorageBuffer:
                resources_.push_back({w[2], at, false});
                filter_[w[2] % filter_.size()] = true;
                return;
            default: return;
        }
    }

    void mark_used(uint32_t word) {
        for (Resource& r : resources_)
            if (r.id == word) r.used = true;
    }

    void decorate(const uint32_t* w, uint32_t length) {
        if (length < 3) return;
        uint32_t Facts::*field;
        switch (w[2]) {
            case DecorationBufferBlock:
                if (Facts* f = facts_to_fill(w[1])) f->buffer_block = true;
                return;
            case DecorationBuiltIn: field = &Facts::builtin; break;
            case DecorationLocation: field = &Facts::location; break;
            case DecorationComponent: field = &Facts::component; break;
            case DecorationBinding: field = &Facts::binding; break;
            case DecorationDescriptorSet: field = &Facts::set; break;
            default: return;
        }
        if (length < 4) return;
        if (Facts* f = facts_to_fill(w[1])) f->*field = w[3];
    }

    // Which member of a built-in block does it reach? The base is a variable or another chain: both carry their pointer type in word 1.
    void access_chain(const uint32_t* w, uint32_t length, uint32_t at) {
        const uint32_t* result = def(w[1]);
        if (op(result) != OpTypePointer || (result[2] != ClassInput && result[2] != ClassOutput)) return;
        declare(w[2], at);
        const uint32_t* base = def(w[3]);
        if (op(base) != OpVariable && op(base) != OpAccessChain && op(base) != OpInBoundsAccessChain) return;
        const uint32_t* pointer = def(base[1]);
        if (op(pointer) != OpTypePointer) return;
        uint32_t type = pointer[3], k = 4;
        for (; k < length && is_array(def(type)); k++) type = def(type)[2];
        if (k == length || op(def(type)) != OpTypeStruct) return;
        const std::optional<uint32_t> member = constant(w[k]);
        if (!member) return;
        for (const MemberBuiltin& m : member_builtins_)
            if (m.type == type && m.member == *member) add_once(side(result[2]).builtins_reached, m.builtin);
    }

    // ---- after the pass ----

    ScalarKind scalar(uint32_t type) const {
        const uint32_t* w = def(type);
        switch (op(w)) {
            case OpTypeFloat: return ScalarKind::Float;
            case OpTypeInt: return w[3] ? ScalarKind::Signed : ScalarKind::Unsigned;
            case OpTypeBool: return ScalarKind::Bool;
            default: return ScalarKind::None;
        }
    }

    const char* add_interface(const uint32_t* w) {
        const uint32_t* pointer = def(w[1]);
        if (op(pointer) != OpTypePointer) return nullptr;
        StageSide& to = side(w[3]);
        const Facts& f = facts(w[2]);
        if (f.builtin != kNone) {
            add_once(to.builtins, f.builtin);
        } else if (f.location != kNone) {
            StageVariable v;
            v.location = f.location;
            v.component = f.component;
            const uint32_t* type = def(pointer[3]);
            uint32_t element = pointer[3];
            if (is_array(type)) {
                if (op(type) == OpTypeArray) v.length = array_length(type);
                element = type[2];
            }
            const uint32_t* t = def(element);
            const bool vector = op(t) == OpTypeVector;
            v.scalar = scalar(vector ? t[2] : element);
            v.width = vector && v.scalar != ScalarKind::None ? t[3] : 1;
            to.variables.push_back(v);
        }
        uint32_t block = pointer[3], length;
        if (!inside_arrays(block, length)) return "an array type contains itself";
        for (const MemberBuiltin& m : member_builtins_)
            if (m.type == block) add_once(to.builtins, m.builtin);
        return nullptr;
    }

    const char* add_binding(const Resource& r) {
        const uint32_t* w = words_ + r.at;
        const Facts& f = facts(r.id);
        const uint32_t* pointer = def(w[1]);
        if (f.set == kNone || f.binding == kNone || op(pointer) != OpTypePointer) return nullptr;
        ShaderResource b;
        b.set = f.set;
        b.binding = f.binding;
        b.used = r.used;
        if (f.name) b.name = text(f.name, 2);
        uint32_t type = pointer[3];
        if (!inside_arrays(type, b.count)) return "an array type contains itself";
        const uint32_t* t = def(type);
        switch (op(t)) {
            case OpTypeStruct:
                b.kind = w[3] == ClassStorageBuffer || facts(type).buffer_block ? ResourceKind::StorageBlock : ResourceKind::UniformBlock;
                break;
            case OpTypeSampler: b.kind = ResourceKind::Sampler; break;
            case OpTypeSampledImage:
                t = def(t[2]);
                if (op(t) != OpTypeImage) return "the image type of a sampled image is not declared";
                b.kind = t[3] == kDimBuffer ? ResourceKind::TextureBuffer : ResourceKind::SampledTexture;
                break;
            case OpTypeImage:
                if (t[7] == 2) b.kind = t[3] == kDimBuffer ? ResourceKind::ImageBuffer : ResourceKind::Image;
                else b.kind = t[3] == kDimBuffer ? ResourceKind::TextureBuffer : ResourceKind::Texture;
                break;
            default: return "the type of a descriptor is missing or not a resource";
        }
        if (op(t) == OpTypeImage) {
            b.texel.dim = static_cast<uint8_t>(t[3]);
            b.texel.compare = t[4] == 1;
            b.texel.layered = t[5] != 0;
            b.texel.multisample = t[6] != 0;
            b.texel.access = static_cast<uint8_t>(t[7]);
            b.texel.format = t[8];
            b.texel.scalar = scalar(t[2]);
        }
        name_origin(b, out_.stage);
        out_.has_support_block |= b.origin.kind == OriginKind::SupportBlock;
        if (b.kind == ResourceKind::StorageBlock) storage_.push_back(r.id);
        binding_ids_.push_back(r.id);
        out_.resources.push_back(std::move(b));
        return nullptr;
    }

    void finish() {
        const std::unordered_set<uint32_t> written = written_vars(words_, count_, storage_);
        for (size_t i = 0; i < out_.resources.size(); i++)
            if (ShaderResource& b = out_.resources[i]; b.kind == ResourceKind::StorageBlock) b.may_write = written.contains(binding_ids_[i]);
        std::stable_sort(out_.resources.begin(), out_.resources.end(), [](const ShaderResource& a, const ShaderResource& b) {
            return std::tie(a.set, a.binding) < std::tie(b.set, b.binding);
        });
        for (StageSide* s : {&out_.input, &out_.output})
            std::stable_sort(s->variables.begin(), s->variables.end(), [](const StageVariable& a, const StageVariable& b) {
                return std::tie(a.location, a.component) < std::tie(b.location, b.component);
            });
    }

    const uint32_t* const words_;
    const size_t count_;
    StageLayout& out_;
    bool has_entry_ = false;
    uint32_t entry_ = 0;
    std::vector<Id> ids_;
    std::vector<Facts> facts_{1};   // [0]: an id without any
    std::vector<MemberBuiltin> member_builtins_;
    std::vector<uint32_t> interface_;    // word indices of the Input and Output variables
    std::vector<Resource> resources_;    // the variables that may be descriptors
    std::array<bool, 4096> filter_{};    // by id modulo its size: could this word be the id of one of resources_?
    std::vector<uint32_t> binding_ids_;  // the variable of each of out_.resources, until they are sorted
    std::vector<uint32_t> storage_;      // those of them that are storage buffers
};
}  // namespace

const ShaderResource* StageLayout::find(uint32_t set, uint32_t binding) const {
    for (const ShaderResource& b : resources)
        if (b.set == set && b.binding == binding) return &b;
    return nullptr;
}

bool reflect_module(const uint32_t* words, size_t count, StageLayout& out, std::string* error) {
    out = {};
    const char* why = Reflector(words, count, out).run();
    if (why && error) *error = why;
    return !why;
}

}  // namespace nxrt::nvn::be
