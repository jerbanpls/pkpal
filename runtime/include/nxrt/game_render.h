// SPDX-License-Identifier: GPL-3.0-or-later
// What the graphics back end may know about one game's rendering (game::Info::render, docs/GAME_BOUNDARY.md). Pure data: the NVN back end
// and the extras read it once, the first time they need it, so it costs the per-draw paths a compare against a cached value at most.
// Every part is optional. A null part turns off what needs it:
//   readback_defer   none: [nvn] readback_defer never defers a read
//   camera           none: no temporal upscaling (FSR 3 / DLSS / DLAA find no camera, nothing is jittered)
//   tonemaps         none: no shader is the tone map (no HDR variant, no scene anti-aliasing, no temporal pass)
//   scene_stretch    none: no scene upscaler (a scene below its targets' size keeps the game's own stretch)
//   loop_guards      none: no compute loop gets its count limited ([nvn] loop_guard has nothing to do)
//   square_quad_fs   none: no quad is made square
//   cs_variants      none: no compute program runs as a variant ([nvn] cs_vote, [nvn] cs_retile have nothing to do)
//   shadow_halves    none: no shadow map keeps a cascade from the previous frame ([gfx] shadow_half has nothing to do)
// Header-only and free of Vulkan, so game.h users that do not link the graphics back end can include it.
#pragma once
#include <cstdint>

namespace nxrt::game {

// [nvn] readback_defer (#276): the one texture shape whose CPU reads (nvnTextureReadTexels) may be served from the previous read while this
// read's copy is queued, so the reading thread never waits for the GPU. Name a small render target the game reads again and again and
// whose consumer tolerates data one read period old (on the console these reads are plain memory reads that get whatever the GPU had
// finished). Every image of this format, extent, level and layer count qualifies; a texture id would not, ids change between sessions.
struct ReadbackShape {
    uint32_t vk_format = 0;                 // the host image's VkFormat (after the back end's format choice)
    uint32_t width = 0, height = 0, depth = 0;
    uint32_t levels = 0, layers = 0;
};

// The scene camera for temporal upscaling (src/gfx/extras/temporal.h): a uniform block of the G-buffer pass's shaders that holds the
// view-projection and the view matrix as floats (column-major 4x4 each). The back end jitters the view-projection of every bound copy of the
// block and reads the camera from the first G-buffer draw of a frame. The block must be at least (max(view_proj, view) + 16) floats long.
struct CameraBlock {
    uint8_t stage = 0;                      // the NVN shader stage the block is bound to (0 vertex, 1 fragment, 2 geometry, 3 tess control,
                                            // 4 tess eval)
    uint8_t slot = 0;                       // its NVN uniform buffer slot in that stage
    uint8_t gbuffer_colors = 0;             // a draw with at least this many colour targets and a depth target is a G-buffer draw
    uint32_t view_proj = 0;                 // float index of the view-projection (jittered by the game when it has its own TAA)
    uint32_t view = 0;                      // float index of the view matrix (an orthonormal rotation plus translation)
    // History reset on a camera cut: the camera moved more than max(cut_min, cut_per_ms * frame ms) world units since the last frame.
    double cut_min = 0, cut_per_ms = 0;
    double meters_per_unit = 1.0;           // the length of one world unit in metres (the upscaler's depth heuristics are in metres)
};

// The game's tone-map fragment shader, matched by structure (src/gfx/extras/hdr_tonemap_patch.h). The first entry that matches a shader wins.
enum class ToneMapKind : uint8_t {
    Curve,                                  // a per-channel curve into two 3D grading volumes (spirv_hdr_tonemap)
    LutShaper,                              // a log shaper Fma(x, shaper_scale, shaper_bias) per channel into a grading LUT (spirv_hdr_tonemap_lut)
};
struct ToneMapMatch {
    ToneMapKind kind = ToneMapKind::Curve;
    uint32_t max_words = 0;                 // shaders with more SPIR-V words are not tried with this entry (0: no limit)
    float shaper_scale = 0, shaper_bias = 0;   // LutShaper: the shaper's Fma constants, compared bit for bit
};

// [nvn] loop_guard: a compute shader whose loop count is a constant buffer word and that walks a texel buffer table (spirv_limit_count in
// src/gfx/nvn/nvn_spirv_patch.h). Names are the shader translator's variable names; one entry per count (a shader may have several).
struct LoopGuard {
    const char* shader = nullptr;           // the shader's cache hash, as the back end names it ("0f9696499923d6d3")
    const char* count_var = nullptr;        // the uniform block that holds the count ("cp_c3")
    uint32_t word = 0;                      // the count's 32-bit word in that block
    const char* table_var = nullptr;        // the texel buffer the loop walks ("cp_t_cb0_10")
    uint32_t stride = 1;                    // texels an item
};

// The draw that enlarges a scene rendered below its targets' size (extras::scene_fraction) over the frame. The game renders the scene and
// its post chain into the top-left part of full-size targets, and one later copy draw stretches that part over a target of the same size
// (its texture coordinates span the fraction): a draw whose fragment shader is `shader`, into a colour target at least as large as its one
// sampled 2D colour input, after the frame's tone-map draw. The same shader may make other copies (into smaller targets, or before the
// tone map); they are left alone. The scene upscalers ([upscale] mode fsr1, nis, nearest) replace the bilinear stretch of that draw.
// An entry with into_window set is instead the draw that enlarges a smaller scene image into the window texture (under a render scale
// with the 2D at the screen's size, [gfx] ui_native): only [gfx] scene_sharpen acts there today; the player's scene upscaler
// at that draw is a follow-up (it would change what an upscaler does with ui_native).
struct SceneStretch {
    const char* shader = nullptr;           // the fragment shader's cache hash, as the back end names it ("c4664b38f6a87835")
    bool into_window = false;
};

// A compute program the back end may run as an equivalent variant (src/gfx/nvn/nvn_spirv_compute.cpp), bit for bit the same results:
//   Retile        a smaller workgroup over the same grid (spirv_retile): the program derives its cell only as WorkgroupId * size +
//                 LocalInvocationId, has no shared memory, barrier or subgroup operation; the dispatch gets proportionally more groups.
//                 [nvn] cs_retile = WxH.
//   VoteAllFalse  its one subgroup "all" vote is false (spirv_vote_all_false): the vote picks a same-address reduction before an atomic
//                 add, and the game's lanes never share an address, so the plain per-lane atomic it falls back to is the same sum.
//                 [nvn] cs_vote.
enum class ComputeVariantKind : uint8_t { Retile, VoteAllFalse };
struct ComputeVariant {
    const char* shader = nullptr;           // the shader's cache hash, as the back end names it
    ComputeVariantKind kind = ComputeVariantKind::Retile;
};

// [gfx] shadow_half (src/gfx/nvn/nvn_replay_draw.cpp): the game's shadow map is a square depth-only target (no colour attachment, a
// power of two of at least 256 texels a side) holding two cascades, one per horizontal half, and the far cascade changes little from frame
// to frame while the camera stands still. far_bottom: the far cascade is the bottom half (viewports from half the height down), else the top.
struct ShadowHalves {
    bool far_bottom = true;
};

struct Render {
    const ReadbackShape* readback_defer = nullptr;
    const CameraBlock* camera = nullptr;
    const ToneMapMatch* tonemaps = nullptr;
    uint32_t tonemap_count = 0;
    const LoopGuard* loop_guards = nullptr;
    uint32_t loop_guard_count = 0;
    const SceneStretch* scene_stretch = nullptr;
    uint32_t scene_stretch_count = 0;
    // The lowest [upscale] scene_scale percent the game's picture stays correct at (automatic resolution and a game's settings rows go no
    // lower). 25 = the key's own limit.
    int scene_scale_min = 25;
    // 2D that the game sizes in fractions of its 2D canvas with a fixed 16:9 ratio, as quads in canvas units drawn with this fragment shader
    // (its cache hash): on a canvas of another shape it comes out stretched. A mask blended into the destination's alpha (an iris wipe's) is
    // drawn square; a stencil clip mask and the content drawn after it are drawn as at 16:9 about the mask's centre, other pictures about the
    // canvas's centre (src/gfx/nvn/nvn_replay_square.cpp).
    const char* square_quad_fs = nullptr;
    // A decal pass the game draws into the 3D picture with depth test and write before the frame's camera block is bound, from a projection
    // block of its own (vertex stage slot 0, a view-projection in floats 0..15), with this vertex and fragment shader (cache hashes). Under a
    // temporal upscaler that projection gets the frame's jitter too (src/gfx/nvn/nvn_replay_upscale.cpp marker_draw), or the jittered ground
    // wins the depth test at some jitter phases and the decal flickers.
    const char* jitter_decal_vs = nullptr;
    const char* jitter_decal_fs = nullptr;
    const ComputeVariant* cs_variants = nullptr;
    uint32_t cs_variant_count = 0;
    const ShadowHalves* shadow_halves = nullptr;
};

}  // namespace nxrt::game
