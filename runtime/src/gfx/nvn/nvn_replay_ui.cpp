// SPDX-License-Identifier: GPL-3.0-or-later
// The game's 2D over its picture: the textures the game presents, and what is done at the first draw into them (#572).
// Render thread only (the replay and the present both run there).
#include "nvn_replay_internal.h"
#include "extras/dlssg.h"

namespace nxrt::nvn::be::gpu {

namespace {
// The last textures presented. The game presents its window textures in turn (two or three), so these are exactly those within a few
// frames. Held by reference so a slot never names a texture object that was freed and made again at the same address.
struct Presented {
    static constexpr size_t kSlots = 4;
    Ref<Texture> tex[kSlots];
    size_t next = 0;
};
Presented g_presented;
}  // namespace

void replay_note_presented(Texture* t) {
    if (!t) return;
    for (const Ref<Texture>& r : g_presented.tex)
        if (r.get() == t) return;
    g_presented.tex[g_presented.next++ % Presented::kSlots] = Ref<Texture>::share(t);
}

namespace replay {

// This draw's colour target 0 is one of the textures the game presents.
static bool into_presented() {
    if (S.ncolor == 0 || !S.color_tex[0]) return false;
    Texture* target = S.color_tex[0].get();
    for (const Ref<Texture>& r : g_presented.tex)
        if (shares_image(target, r.get())) return true;
    return false;
}

void capture_before_ui(const TranslatedShader* vs) {
    if (!extras::dlssg::needs_capture() || !vs || vs->layout.input.variables.empty() || g_xfb.active || !into_presented()) return;
    auto* t = S.color_tex[0].get();
    end_pass_full_barrier();
    const auto old = tex_layout(t);
    tex_transition(t, *F, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    extras::dlssg::capture(device(), F->cb, tex_image(t), tex_present_format(t), tex_image_extent(t));
    tex_transition(t, *F, old);
}

bool g_drew_2d = false;

void note_first_2d() {
    if ((S.color.blend_enable_mask & 1) && into_presented()) g_drew_2d = true;
}

void ui_shutdown() { g_presented = Presented(); }

}  // namespace replay
}  // namespace nxrt::nvn::be::gpu
