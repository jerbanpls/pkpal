// SPDX-License-Identifier: GPL-3.0-or-later
// A phone's scene upscale writes the game's stretch target itself (nvn_gpu_internal.h tex_blit_from; nvn_replay_upscale.cpp), and a window
// pass on the 3D scene's depth target gets an enlarged copy of it (tex_depth_twin).
#include "nvn_gpu_texture_internal.h"

namespace nxrt::nvn::be::gpu {
using namespace tex;

bool tex_blit_from(Texture* t, Frame& f, VkImage src, VkFormat src_fmt, VkExtent2D ext) {
    TexGpu* g = tex_or_null(t);
    if (!g || g->depth || !src || !(g->usage & VK_IMAGE_USAGE_TRANSFER_DST_BIT)) return false;
    const auto has = [](VkFormat fm, VkFormatFeatureFlags need) {
        VkFormatProperties p{};
        vkGetPhysicalDeviceFormatProperties(device().physical(), fm, &p);
        return (p.optimalTilingFeatures & need) == need;
    };
    static VkFormat ok_src = VK_FORMAT_UNDEFINED, ok_dst = VK_FORMAT_UNDEFINED;   // the pair last found to work (one call a frame)
    if (src_fmt != ok_src || g->format != ok_dst) {
        if (!has(src_fmt, VK_FORMAT_FEATURE_BLIT_SRC_BIT) || !has(g->format, VK_FORMAT_FEATURE_BLIT_DST_BIT)) {
            static bool told = false;
            if (!told) {
                told = true;
                NXLOG_W(kTag, "scene upscale: format %d cannot be blitted into format %d: the game's own stretch draws", static_cast<int>(src_fmt),
                        static_cast<int>(g->format));
            }
            return false;
        }
        ok_src = src_fmt;
        ok_dst = g->format;
    }
    move_layout(f, *g, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0);
    const int32_t w = static_cast<int32_t>(ext.width), h = static_cast<int32_t>(ext.height);
    VkImageBlit b{};
    b.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    b.srcOffsets[1] = {w, h, 1};
    b.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    b.dstOffsets[1] = {w, h, 1};
    vkCmdBlitImage(f.cb, src, VK_IMAGE_LAYOUT_GENERAL, g->img.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &b, VK_FILTER_NEAREST);
    return true;
}

static bool supports_blit(const TexGpu* g) {
    static std::unordered_map<VkFormat, bool> known;   // render thread
    const auto [it, fresh] = known.emplace(g->format, false);
    if (fresh) {
        constexpr VkFormatFeatureFlags kNeed = VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_BLIT_DST_BIT;
        VkFormatProperties p{};
        vkGetPhysicalDeviceFormatProperties(device().physical(), g->format, &p);
        it->second = (p.optimalTilingFeatures & kNeed) == kNeed;
        if (g->depth && !it->second)
            NXLOG_W(kTag, "ui_native: depth format %d cannot be blitted: a window pass on the 3D scene's depth target renders the 3D at the window's scale",
                    static_cast<int>(g->format));
    }
    return it->second;
}

bool tex_can_blit_self(Texture* t) {
    TexGpu* g = tex_or_null(t);
    constexpr VkImageUsageFlags kBoth = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    if (!g || g->depth || g->type != VK_IMAGE_TYPE_2D || t->b.samples > 1 || (g->usage & kBoth) != kBoth || is_srgb(g->format) || !g->fmt || g->fmt->is_snorm ||
        device().properties().vendorID != 0x5143) return false;
    return supports_blit(g);
}

bool tex_depth_twin_ok(Texture* t) {
    TexGpu* g = tex_or_null(t);
    if (!g || !g->depth || !g->img || g->type != VK_IMAGE_TYPE_2D || t->b.samples > 1 || g->layers != 1 || !(g->usage & VK_IMAGE_USAGE_TRANSFER_SRC_BIT)) return false;
    return supports_blit(g);
}

// The twin is only read by the draws seen (depth test on, depth writes off); a write or a clear in such a pass lands in the twin and does
// not reach the target.
VkImageView tex_depth_twin(Texture* t, Frame& f, float scale, VkImageLayout layout, VkExtent2D* ext) {
    TexGpu* g = tex_or_null(t);
    if (!g || !g->img) return VK_NULL_HANDLE;
    const uint32_t w = scaled_side(static_cast<uint32_t>(t->b.width), scale), h = scaled_side(static_cast<uint32_t>(t->b.height), scale);
    if (g->twin && (g->twin_ext.width != w || g->twin_ext.height != h)) {
        gfx::Image old = g->twin;
        const VkImageView ov = g->twin_view;
        defer_destroy([old, ov]() mutable { vkDestroyImageView(vkdev(), ov, nullptr); device().destroy_image(old); });
        g->twin = {};
        g->twin_view = VK_NULL_HANDLE;
    }
    if (!g->twin) {
        gfx::ImageDesc d;
        d.format = g->format;
        d.width = w;
        d.height = h;
        d.usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        d.create_view = false;
        d.name = "nvn depth twin";
        std::string err;
        if (device().create_image(d, &g->twin, &err) != VK_SUCCESS) {
            NXLOG_W(kTag, "texture %u: no %ux%u copy of its depth for a window pass (%s): the pass draws without depth", t->id, w, h, err.c_str());
            g->twin = {};
            return VK_NULL_HANDLE;
        }
        VkImageViewCreateInfo vi = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        vi.image = g->twin.image;
        vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
        vi.format = g->format;
        vi.subresourceRange = {g->aspect, 0, 1, 0, 1};
        vkCreateImageView(vkdev(), &vi, nullptr, &g->twin_view);
        g->twin_ext = {w, h};
        g->twin_gen = UINT64_MAX;
        NXLOG_I(kTag, "texture %u: depth %ux%u (scale %.3f) copied to %ux%u for the window passes that use it ([gfx] ui_native)", t->id, g->base.width,
                g->base.height, g->scale, w, h);
    }
    if (g->twin_gen != g->wgen[0]) {   // the target was written since the last copy (every frame the 3D passes run)
        move_layout(f, *g, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        image_barrier(f.cb, g->twin.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, g->aspect, 0, 1, 0, 1);
        VkImageBlit b{};
        b.srcSubresource = {g->aspect, 0, 0, 1};
        b.srcOffsets[1] = {static_cast<int32_t>(g->base.width), static_cast<int32_t>(g->base.height), 1};
        b.dstSubresource = {g->aspect, 0, 0, 1};
        b.dstOffsets[1] = {static_cast<int32_t>(w), static_cast<int32_t>(h), 1};
        vkCmdBlitImage(f.cb, g->img.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, g->twin.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &b, VK_FILTER_NEAREST);
        g->twin_layout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        g->twin_gen = g->wgen[0];
    }
    // every pass on the twin: into this pass's layout, after the previous pass's depth reads and writes
    image_barrier(f.cb, g->twin.image, g->twin_layout, layout, g->aspect, 0, 1, 0, 1);
    g->twin_layout = layout;
    *ext = g->twin_ext;
    return g->twin_view;
}

}  // namespace nxrt::nvn::be::gpu
