// SPDX-License-Identifier: GPL-3.0-or-later
// SPIR-V rewrites the back end applies to the translated shaders when it builds a pipeline (render thread). The offline translator
// knows one shader at a time; the console's rules are looser than Vulkan's about what the stages of a pipeline have to agree on.
//
//   spirv_add_outputs   a fragment shader reads varyings (or an indexed array of them) that the stage before it never declared. The
//                       console hands it undefined values; Vulkan wants an output in every slot (VUID-RuntimeSpirv-OpEntryPoint-08743).
//                       The producer gets unwritten outputs there.
//   spirv_dual_source_output
//                       a fragment shader of a draw with dual-source blending: the console takes the second blend source from render
//                       target 1's output; Vulkan from the output at Location 0, Index 1 (and allows a single such attachment).
//
//   spirv_add_xfb      a vertex shader that runs with transform feedback: the Location outputs are captured into buffer 0 in Location
//                       order, each narrowed to the components the shader stores (a vec4 whose xyz are written is captured as 12
//                       bytes), tightly packed. The console's layout lives in the driver's compile data; this is the layout the
//                       game's stream-out shaders use (docs/S4e.md).
//
//   spirv_init_outputs  a vertex, tessellation evaluation or geometry shader that writes only some components of a Location output (the
//                       sky dome's vertex shader stores .w of one vec4 and .xyz of others) while the next stage reads all four. The
//                       console (and Ryujinx) start every user output at (0,0,0,1); in Vulkan an unwritten component is undefined: AMD's
//                       Windows driver happens to hand 0, Mesa RADV hands garbage (a NaN that blacks out the HDR frame). The entry point
//                       now stores (0,0,0,1) to every Location output first, and a geometry shader again after each emitted vertex.
//
//   spirv_base_instance_from_c0
//                       a vertex shader that adds NVN's base instance word c[0] + 0x644 to the instance ID (GLSLC's instance
//                       index; the translation reads `gl_InstanceIndex - gl_BaseInstance + c0[100].y`). The word is the draw's
//                       base instance, which for an indirect draw lives in the arguments the GPU may write (and a multi-draw has
//                       one per draw). Each load of c0[100].y becomes a load of the BaseInstance built-in, which Vulkan takes from
//                       the draw itself, direct or indirect.
//
//   spirv_ballot_per_lane
//                       a compute shader's warp-aggregated atomic counter (ballot(true), the highest lane leads, adds the bit count
//                       for all, hands each lane its slot by a shuffle plus its rank) can stop NVIDIA GPUs for good after some lanes
//                       returned (device lost). Each such ballot becomes the lane's own bit: every lane leads itself and adds 1.
//                       nvn_spirv_ballot.cpp.
//
//   spirv_limit_count   a compute shader whose loop runs to a count read from a constant buffer word and walks the items of a texel buffer
//                       table. A count that is not the game's (a stale or garbage word) runs the loop for seconds and NVIDIA's driver
//                       drops the device (the parent project D-1, D-11). The count, where it is compared, becomes min(count, the items the
//                       table holds, 4096), or min(count, 4096). nvn_spirv_loop_guard.cpp.
//
//   spirv_subgroup32   a fragment or compute shader on a GPU that does not run it 32 wide (Adreno: 64 or 128, Mali: 16, and it cannot
//                       be asked for 32): NVIDIA's warp operations (lane id, SHFL, VOTE, ballot words, lane masks) as aligned 32-lane slices of the
//                       subgroup, quad shuffles as quad swaps; the shuffle helpers inlined (Adreno's compiler crashes on a shuffle in a
//                       function). nvn_spirv_subgroup.cpp.
//
//   spirv_frag_quad_warp
//                       a fragment shader on a GPU without subgroup operations in the fragment stage (Mesa Turnip on Adreno 6xx: they
//                       stop the GPU there): the warp is the pixel quad, read with FragCoord and fine derivatives. nvn_spirv_frag_quad.cpp.
//
// The idea (pattern-matching on the module's declarations, new ids from the bound) follows SuperMarioWonderRecomp's
// nvn_spirv_patch.cpp (MIT); the code is new.
#pragma once
#include <cstdint>
#include <vector>

namespace nxrt::nvn::be::gpu {

enum class SpvScalar : uint8_t { Float, Sint, Uint };

struct SpvOutputSlot {
    uint32_t location = 0;
    SpvScalar type = SpvScalar::Float;
};

// Adds one never-written vec4 Output variable per slot (a 4-component vector of the slot's scalar type) to the entry point of `in`.
// Returns false (out untouched) when the module cannot be rewritten (malformed, no entry point, a slot that already has an output).
bool spirv_add_outputs(const std::vector<uint32_t>& in, const std::vector<SpvOutputSlot>& slots, std::vector<uint32_t>& out);

// Vertex inputs that carry integers. The console hands a vertex shader the raw bits of an integer vertex attribute (RGBA8UI bone
// indices, say) in the float registers the translation reads, and the translated shader declares every input as a float and
// bitcasts it where it wants an integer. A Vulkan integer format needs an integer input. For each slot the Input variable becomes a
// Private variable and a new Input variable of uvec4 (ivec4) takes its Location; the entry point copies it over with an OpBitcast, so
// the shader reads the same bits as on the console. The slot's input is a vec4 of floats, or an element of an Input array of vec4 (the
// translation of a shader that indexes its attributes by a computed value): then the array becomes Private as a whole, every Location it
// covers gets its own new Input (float, uvec4 or ivec4 by what the draw feeds) and the entry point builds the array from them. False (out
// untouched) otherwise.
struct SpvIntSlot {
    uint32_t location = 0;
    bool is_signed = false;
};
bool spirv_int_attributes(const std::vector<uint32_t>& in, const std::vector<SpvIntSlot>& slots, std::vector<uint32_t>& out);
// The vertex input locations (is_signed = false) a game would have to feed with integer attributes: the vector inputs whose every use, in any
// component, is a bitcast to a 32-bit integer (the translator reads raw integer attribute bits that way). A guess from the code alone, made
// so the patched variant can be compiled before the first draw; a draw whose real integer slots differ builds its own variant.
std::vector<SpvIntSlot> spirv_predict_int_inputs(const std::vector<uint32_t>& in);

// A geometry shader the translator made for a console "passthrough" geometry shader (the hardware copies every attribute of the input
// vertices to the output vertices; the shader code only sets the position and gl_Layer, so its translation writes no Location output at
// all). Adds the outputs for `slots` like spirv_add_outputs and makes the k-th OpEmitVertex copy the input at the same Location of vertex k.
// Needs an Input array [3] of vec4 at each slot's Location and exactly three OpEmitVertex in a module with triangle input. False (out
// untouched) otherwise; the caller then uses spirv_add_outputs.
bool spirv_gs_passthrough(const std::vector<uint32_t>& in, const std::vector<SpvOutputSlot>& slots, std::vector<uint32_t>& out);

// A fragment shader that compares against a shadow map (OpImageSampleDref* with a 2D coordinate). The game's PCF takes 16 samples one texel of
// the size it made the map with apart, each a bilinear 2x2 footprint. On a map made larger (S times, the support buffer's render_scale[1 + i])
// the footprints no longer meet and the shadow edge shows bands. Each sample becomes, when S > 1, the average of 3 x 3 samples a third of
// that texel (S / 3 / size) apart, centred on the coordinate; S = 1 (the map as the game made it): the sample as it was.
// `taps` gets the number of samples changed. False (out untouched) when the module has no such sample or lacks what the patch needs.
bool spirv_shadow_blur(const std::vector<uint32_t>& in, std::vector<uint32_t>& out, int* taps = nullptr);

// Moves the fragment output at Location 1 to Location 0, Index 1. False (out untouched) when the module has no such output.
bool spirv_dual_source_output(const std::vector<uint32_t>& in, std::vector<uint32_t>& out);

// A fragment shader of a pass without colour attachments: every Location output becomes a private variable (the decorations go, and
// the entry point's interface loses them before SPIR-V 1.4). False (out untouched) when no Location output exists or a built-in output
// (FragDepth, SampleMask) does.
bool spirv_outputs_to_private(const std::vector<uint32_t>& in, std::vector<uint32_t>& out);

// Stores the console's start value (component 3 = 1, the others 0, counted from the Component decoration; 1.0f for floats, 1 for
// integers) to every Location output a Vertex / TessellationEvaluation / Geometry entry point lists, right after the leading OpVariables
// of its first block, and in a geometry shader again after every OpEmitVertex / OpEmitStreamVertex. Covers scalars and vectors of 32-bit
// float / int and Output arrays of them; built-ins are left alone. False (out untouched) for another stage, an unexpected module or
// nothing to initialise.
bool spirv_init_outputs(const std::vector<uint32_t>& in, std::vector<uint32_t>& out);

// [nvn] reduced_precision: the module as the translator would have written it with QueryHostReducedPrecision() = true (Ryujinx's
// HostCapabilities.ReducedPrecision, the mode the parent project translates with), without translating again. That mode changes exactly two
// things in SPIR-V (tools/shaders/third_party/ryubing CodeGen/Spirv): no NoContraction on the float results of binary / ternary ops, so the
// driver may fuse a multiply and an add, except on the ops ForcePreciseEnable marks (fragment stage only: the FP32 add of a constant whose
// result is the divisor of 1.0 / x, so a small bias against a division by zero is not rounded away); and Invariant on every BuiltIn Position
// (the variable, or member of a gl_PerVertex block). Here every OpDecorate NoContraction goes except, in a fragment module, the one on an
// OpFAdd whose second operand is a float constant and whose result reaches the divisor of an OpFDiv with constant 1.0 as dividend, directly
// or through a Function variable (stores and loads, bitcasts peeled). That keeps a superset of the translator's precise ops. A BuiltIn
// Position decoration gets an Invariant next to it. False (out untouched) when the module is malformed or nothing changes.
bool spirv_reduced_precision(const std::vector<uint32_t>& in, std::vector<uint32_t>& out);

struct SpvXfbOutput {
    uint32_t location, components, offset;   // offset in bytes inside a captured vertex
};
// Adds XfbBuffer / XfbStride / Offset decorations, the TransformFeedback capability and the Xfb execution mode. layout receives the
// captured outputs, stride the bytes of one captured vertex. False (out untouched): no Location outputs or an unexpected module.
bool spirv_add_xfb(const std::vector<uint32_t>& in, std::vector<uint32_t>& out, std::vector<SpvXfbOutput>* layout, uint32_t* stride);

// Replaces every OpLoad of c[0] word 0x644 (an access chain into the variable named "c0" / "<stage>_c0" with the constant indices 0,
// 100, 1) by a load of the module's BaseInstance input, bitcast to the loaded type. Vertex modules that already declare BaseInstance
// only (the translator declares it whenever the code reads the instance ID). False (out untouched) when nothing matches.
bool spirv_base_instance_from_c0(const std::vector<uint32_t>& in, std::vector<uint32_t>& out);

struct BallotRewrite {
    int ballots = 0;       // ballots rewritten
    int groups = 0;        // counters found (a group of ballots joined by what they meet)
    int groups_left = 0;   // of those, left as translated (a use the rewrite would change); then the module is left alone
};
// Each warp-aggregated counter's ballot(true) (the leader's FindUMsb, the count's BitCount added by an OpAtomicIAdd inside the leader
// test, the rank's BitCount of LtMask & ballot added to the result the shuffle helper hands out) becomes uvec4(1 << lane, 0, 0, 0),
// every ballot of a counter or none: each lane leads itself, adds its own share and gets a slot of its own (as many slots, in the same
// range, as before; only which lane takes which within a warp changes). Assumes 32-lane subgroups. Other ballots (REDUX / MATCH masks,
// first-lane broadcasts) are left alone. False (out untouched) when nothing is rewritten; stats filled either way when given.
bool spirv_ballot_per_lane(const std::vector<uint32_t>& in, std::vector<uint32_t>& out, BallotRewrite* stats = nullptr);

struct Subgroup32Rewrite {
    int lane_loads = 0, shuffles = 0, quad_shuffles = 0, ballots = 0, masks = 0, votes = 0, inlined = 0;
};
// The game's warp operations (NVIDIA's 32 lanes) on a stage the GPU does not run 32 wide (Adreno: 64 or 128 in fragment and compute, Mali:
// 16, with no way to ask for 32). Each aligned 32-lane slice of the subgroup becomes one warp (nvn_spirv_subgroup.cpp): SubgroupLocalInvocationId
// loads give lane & 31, a shuffle reads id | (lane & ~31), word 0 of a ballot or of a Subgroup*Mask becomes word lane >> 5,
// Any / All become ballot tests in that word. The translator's shuffle helper functions are inlined first (Adreno's compiler crashes on a
// shuffle outside the entry point; `inlined` counts the calls). quad_ops (the GPU has VK_SUBGROUP_FEATURE_QUAD_BIT): in a fragment shader a shuffle from
// another lane of the same quad reads it with OpGroupNonUniformQuadSwap (helper invocations take part). runs_wide(execution model,
// compute workgroup invocations) says whether the module's stage runs at another width; false leaves the module alone. On a subgroup
// narrower than 32 the slice is the whole subgroup: the lane, index and word rewrites change nothing, the quad swaps and inlining remain. False (out
// untouched) as well when the module has no warp operation, has one the translator never writes, or was rewritten already (an
// OpSourceExtension "nxrt.subgroup32" marks the result).
bool spirv_subgroup32(const std::vector<uint32_t>& in, bool (*runs_wide)(uint32_t execution_model, uint64_t invocations), bool quad_ops,
                      std::vector<uint32_t>& out, Subgroup32Rewrite* stats = nullptr);

struct FragQuadRewrite {
    int lane_loads = 0, shuffles = 0, votes = 0;
    uint32_t unsupported = 0;   // the opcode that left the module alone: a subgroup operation or use the translator never writes
};
// The game's warp operations in a fragment module, for a GPU whose subgroupSupportedStages lacks the fragment stage (nvn_spirv_frag_quad.cpp).
// A SubgroupLocalInvocationId load gives the pixel's place in its quad, (x & 1) | (y & 1) << 1 from FragCoord (declared when the module
// has none); an OpGroupNonUniformShuffle of a float gives the value of the quad neighbour at source ^ lane (1 beside, 2 below or above,
// 3 across) through OpDPdxFine / OpDPdyFine, exact, and the lane's own value for a source outside the quad; Any / All give the lane's
// own predicate. The GroupNonUniform capabilities and the lane variable go, DerivativeControl comes with the first shuffle: the result
// has no subgroup operation. Run before spirv_subgroup32, which then finds nothing to do in the module. False (out untouched) for another
// stage, a module without warp operations, or one with an operation or built-in the translator never writes there (`unsupported` names it).
bool spirv_frag_quad_warp(const std::vector<uint32_t>& in, std::vector<uint32_t>& out, FragQuadRewrite* stats = nullptr);

// A GPU without shaderClipDistance / shaderCullDistance (Mali): every store to a ClipDistance or CullDistance output (a gl_PerVertex member
// or a variable) of a vertex, tessellation or geometry module goes, with the access chains that reach them (Mali r54p2's compiler segfaults
// on the stores, and still on a leftover access chain); the declarations stay, as in every module that never writes them. The
// game's clip planes then clip nothing (nvn_spirv_caps.cpp; what that costs is in the caller's comment). `stores` gets the stores dropped.
// False (out untouched) for another stage, a module without such a store, or one that reads or copies them (the translator never does).
bool spirv_drop_clip_cull(const std::vector<uint32_t>& in, std::vector<uint32_t>& out, int* stores = nullptr);

// A GPU without vertexPipelineStoresAndAtomics (Mali): the storage buffers of a vertex, tessellation or geometry module that only reads
// them get NonWritable on every member of their block (Vulkan requires it there then). `buffers` gets the blocks decorated. False (out
// untouched) for another stage, no storage buffer, members all NonWritable already, or a store / atomic into one (that module really
// writes: it needs the feature).
bool spirv_readonly_vertex_buffers(const std::vector<uint32_t>& in, std::vector<uint32_t>& out, int* buffers = nullptr);

// The count: word `word` of the uniform block named count_var (an access chain count_var[0][word / 4][word % 4], loaded and bitcast to a
// 32-bit int or uint). The table: the UniformConstant variable named table_var, a sampled image of a Dim Buffer image, stride texels an item.
struct SpvCountLimit {
    const char* count_var = nullptr;
    uint32_t word = 0;
    const char* table_var = nullptr;
    uint32_t stride = 1;
};
// Every integer comparison that takes the count read gets min(count, (table texels + stride - 1) / stride) instead (by_table and a
// table_var), or min(count, 16384): a signed minimum for a count read as int, an unsigned one for uint. Adds ImageQuery when the module
// lacks it. Returns the comparisons changed; 0 (out untouched) when nothing matches.
int spirv_limit_count(const std::vector<uint32_t>& in, const SpvCountLimit& limit, bool by_table, std::vector<uint32_t>& out);

// Compute variants (nvn_spirv_compute.cpp, game::ComputeVariant). spirv_retile: the workgroup made tx x ty when the module derives its
// cell only as WorkgroupId * LocalSize + LocalInvocationId (x and y), with no other built-in, shared memory, barrier or subgroup
// operation; *fx / *fy are the factors the dispatch's group counts grow by. spirv_vote_all_false: the module's one OpGroupNonUniformAll
// becomes false (valid only where the caller knows the vote never holds for two lanes). Both: false and `out` untouched when the module
// is not of that shape.
bool spirv_retile(const std::vector<uint32_t>& in, uint32_t tx, uint32_t ty, std::vector<uint32_t>& out, uint32_t* fx, uint32_t* fy);
bool spirv_vote_all_false(const std::vector<uint32_t>& in, std::vector<uint32_t>& out);

// Uniform block reads at a computed offset (nvn_spirv_ubo_vec4.cpp). A vertex module's data[b >> 4][(b >> 2) & 3] gets its component as a
// constant where the arithmetic proves it, and the words of one vec4 read in one block become one vec4 load: same values, fewer loads and no
// selection at run time. `reads` gets the reads changed. False (out untouched) for another stage or a module without such a read.
bool spirv_ubo_whole_vec4(const std::vector<uint32_t>& in, std::vector<uint32_t>& out, int* reads = nullptr);

// Two nested dispatch loops taken out (nvn_spirv_unloop.cpp): a vertex module whose two loops only pick one of three paths through three
// local bool flags becomes plain selections, with the same values and side effects. False (out untouched) for another stage or a module
// where any part of that is not proven.
bool spirv_unloop_two_stage(const std::vector<uint32_t>& in, std::vector<uint32_t>& out);

// The translator's texelFetch and textureSize helpers without the render scale (nvn_spirv_unscaled.cpp), for draws whose texture scales are all 1:
// the same results, and the driver drops the scale's load and the scaled paths. False (out untouched) when the module has no such helper.
bool spirv_unscaled_fetch(const std::vector<uint32_t>& in, std::vector<uint32_t>& out);

// The lighting and forward fragment shaders made cheaper for a mobile compiler, with the same values for every pixel (dropping a repeated
// minimum may change the sign of a zero or the result for a NaN, which SPIR-V leaves open anyway). Each takes a fragment module and returns false (out untouched)
// for another stage or a module where its pattern is not there or not proven.
//   spirv_frag_unloop (nvn_spirv_frag_unloop.cpp): loops that only steer which path runs next become plain selections.
//   spirv_frag_fetch_sink (nvn_spirv_frag_fetch.cpp): a texture read whose value is used on one path only moves to that path.
//   spirv_frag_shadow_loops (nvn_spirv_frag_shadow.cpp): a repeated minimum goes, and unrolled shadow map taps become one loop again.
//   spirv_frag_ubo_groups (nvn_spirv_frag_ubo.cpp): the words of one vec4 of a uniform block are read with one load.
bool spirv_frag_unloop(const std::vector<uint32_t>& in, std::vector<uint32_t>& out);
bool spirv_frag_fetch_sink(const std::vector<uint32_t>& in, std::vector<uint32_t>& out);
bool spirv_frag_shadow_loops(const std::vector<uint32_t>& in, std::vector<uint32_t>& out);
bool spirv_frag_ubo_groups(const std::vector<uint32_t>& in, std::vector<uint32_t>& out);
// All of them in order (nvn_spirv_frag_passes.cpp). They depend on the words only, so the key file's stand-in shaders get the same module.
bool spirv_frag_passes(const std::vector<uint32_t>& in, std::vector<uint32_t>& out);

}  // namespace nxrt::nvn::be::gpu
