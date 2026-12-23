// SPDX-License-Identifier: GPL-3.0-or-later
// What the fragment shader rewrites (nvn_spirv_frag_*.cpp) share: opcode names, the instruction list, which operands are ids, and the
// block graph of one function with dominators and loop depths.
#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace nxrt::nvn::be::gpu::spv {

enum : uint32_t {
    Magic = 0x07230203u, MaxBound = 1u << 22, OpName = 5, OpMemberName = 6, OpString = 7, OpLine = 8, OpExtension = 10,
    OpExtInstImport = 11, OpExtInst = 12, OpMemoryModel = 14, OpEntryPoint = 15, OpExecutionMode = 16, OpCapability = 17, OpTypeVoid = 19,
    OpTypeBool = 20, OpTypeInt = 21, OpTypeFloat = 22, OpTypeVector = 23, OpTypeImage = 25, OpTypeSampledImage = 27, OpTypeArray = 28,
    OpTypeStruct = 30, OpTypePointer = 32, OpConstantTrue = 41, OpConstantFalse = 42, OpConstant = 43, OpConstantComposite = 44,
    OpFunction = 54, OpFunctionEnd = 56, OpFunctionCall = 57, OpVariable = 59, OpLoad = 61, OpStore = 62, OpCopyMemory = 63,
    OpAccessChain = 65, OpInBoundsAccessChain = 66, OpPtrAccessChain = 67, OpArrayLength = 68, OpDecorate = 71, OpMemberDecorate = 72,
    OpGroupDecorate = 74, OpVectorExtractDynamic = 77, OpVectorShuffle = 79, OpCompositeConstruct = 80, OpCompositeExtract = 81,
    OpCompositeInsert = 82, OpCopyObject = 83, OpSampledImage = 86, OpImageSampleImplicitLod = 87, OpImageSampleExplicitLod = 88,
    OpImageSampleDrefImplicitLod = 89, OpImageSampleDrefExplicitLod = 90, OpImageSampleProjDrefImplicitLod = 93,
    OpImageSampleProjDrefExplicitLod = 94, OpImageFetch = 95, OpImageGather = 96, OpImageDrefGather = 97, OpImageRead = 98,
    OpImageWrite = 99, OpImage = 100, OpImageQuerySamples = 107, OpConvertFToU = 109, OpConvertSToF = 111, OpConvertUToF = 112,
    OpBitcast = 124, OpFNegate = 127, OpIAdd = 128, OpFAdd = 129, OpISub = 130, OpFMul = 133, OpFDiv = 136, OpLogicalOr = 166,
    OpLogicalAnd = 167, OpLogicalNot = 168, OpSelect = 169, OpIEqual = 170, OpULessThan = 176, OpSLessThan = 177,
    OpFOrdGreaterThanEqual = 190, OpShiftRightLogical = 194, OpShiftLeftLogical = 196, OpBitwiseOr = 197, OpBitwiseXor = 198,
    OpBitwiseAnd = 199, OpBitFieldUExtract = 203, OpBitCount = 205, OpDPdx = 207, OpFwidthCoarse = 215, OpAtomicLoad = 227,
    OpAtomicExchange = 229, OpAtomicXor = 242, OpPhi = 245, OpLoopMerge = 246, OpSelectionMerge = 247, OpLabel = 248, OpBranch = 249,
    OpBranchConditional = 250, OpSwitch = 251, OpKill = 252, OpImageSparseSampleImplicitLod = 305, OpImageSparseSampleDrefImplicitLod = 307,
    OpImageSparseSampleDrefExplicitLod = 308, OpImageSparseSampleProjDrefImplicitLod = 311, OpImageSparseSampleProjDrefExplicitLod = 312,
    OpImageSparseFetch = 313, OpImageSparseGather = 314, OpImageSparseDrefGather = 315, OpImageSparseTexelsResident = 316, OpNoLine = 317,
    OpGroupNonUniformElect = 333, OpGroupNonUniformIAdd = 349, OpGroupNonUniformLogicalXor = 364, OpGroupNonUniformQuadSwap = 366,
    OpCopyLogical = 400, OpTerminateInvocation = 4416, OpDemoteToHelperInvocation = 5380, DecorationArrayStride = 6,
    DecorationOffset = 35, DecorationNoContraction = 42, StorageUniformConstant = 0, StorageUniform = 2,
    StorageFunction = 7, ModelFragment = 4,
};

using Words = std::vector<uint32_t>;

struct Inst {
    size_t at;             // word index
    uint32_t op, len;
};

constexpr uint32_t head(uint32_t op, uint32_t len) { return (len << 16) | op; }   // an instruction's first word

// The instruction list of a module; false when its words do not add up.
bool decode(const Words& in, std::vector<Inst>& out);
// Operand k (1: the word after the first) of an instruction is an id the instruction reads or defines, not a literal.
bool is_id(uint32_t op, uint32_t len, uint32_t k);
// The instruction has a result type (operand 1) and a result (operand 2).
bool has_result(uint32_t op);

struct Known { uint32_t zero = 0, one = 0; };   // bits known to be 0, bits known to be 1
// x + c: a bit is known where x's bit is and where the smallest and the largest x carry the same into it.
Known add_constant(Known x, uint32_t c);

// The blocks of one function. Block 0 is its first; everything about dominators holds for reachable blocks only.
struct Graph {
    struct Block {
        uint32_t id = 0;
        size_t beg = 0, end = 0;          // instruction indices: the label, one past the terminator
        std::vector<int> succs, preds;
    };
    std::vector<Block> blocks;
    std::vector<int> block_of;            // label id -> block, -1: none
    std::vector<int> order;               // reachable blocks in reverse postorder
    std::vector<uint8_t> reachable;
    std::vector<int> idom;                // immediate dominator, -1: none
    std::vector<int> loop_depth;          // filled on request only

    bool dominates(int d, int b) const;   // d dominates b
    int common_dominator(const std::vector<int>& bs) const;   // the nearest one, -1 when a block is unreachable

    // The function between instructions `first` (OpFunction) and `last` (OpFunctionEnd). False for a malformed block or a 64-bit switch.
    bool build(const Words& in, const std::vector<Inst>& insts, size_t first, size_t last, bool loops = false);

  private:
    std::vector<uint64_t> dom_;           // one bit set of `words_` words per block
    size_t words_ = 0;
    void find_dominators();
    void find_loops();
};

}  // namespace nxrt::nvn::be::gpu::spv
