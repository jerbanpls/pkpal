// SPDX-License-Identifier: GPL-3.0-or-later
// The game's layer over its picture (nxrt/overlay_canvas.h): the canvas over ImGui's background draw list, clipped to the picture rectangle,
// so the menu and the prompts drawn in the same frame stay on top of it.
#include <cfloat>
#include <imgui_internal.h>   // RegisterUserTexture, UnregisterUserTexture

#include "overlay_impl.h"

#include <cstring>

namespace nxrt::gfx {
namespace {

ImU32 im_color(uint32_t rgba) { return IM_COL32(rgba >> 24, (rgba >> 16) & 0xff, (rgba >> 8) & 0xff, rgba & 0xff); }

using TexFn = std::function<ImTextureData*(const std::shared_ptr<const notices::Image>&)>;

class Canvas final : public OverlayCanvas {
public:
    Canvas(TexFn tex, ImDrawList* dl, float x, float y, float w, float h, float scale, float px_mm)
        : tex_(std::move(tex)), dl_(dl), x_(x), y_(y), w_(w), h_(h), scale_(scale), px_mm_(px_mm) {}
    float width() const override { return w_; }
    float height() const override { return h_; }
    float line_height() const override { return ImGui::GetTextLineHeight(); }
    void line(float x0, float y0, float x1, float y1, uint32_t rgba, float thickness) override {
        dl_->AddLine(ImVec2(x_ + x0, y_ + y0), ImVec2(x_ + x1, y_ + y1), im_color(rgba), thickness * scale_);
    }
    void rect(float x0, float y0, float x1, float y1, uint32_t rgba, float thickness, float radius) override {
        dl_->AddRect(ImVec2(x_ + x0, y_ + y0), ImVec2(x_ + x1, y_ + y1), im_color(rgba), radius, 0, thickness * scale_);
    }
    void fill(float x0, float y0, float x1, float y1, uint32_t rgba, float radius) override {
        dl_->AddRectFilled(ImVec2(x_ + x0, y_ + y0), ImVec2(x_ + x1, y_ + y1), im_color(rgba), radius);
    }
    void arc(float cx, float cy, float r, float a0, float a1, uint32_t rgba, float thickness) override {
        dl_->PathArcTo(ImVec2(x_ + cx, y_ + cy), r, a0, a1);
        dl_->PathStroke(im_color(rgba), 0, thickness * scale_);
    }
    void image(const std::shared_ptr<const notices::Image>& img, float x0, float y0, float x1, float y1, uint32_t tint, float u0, float v0,
               float u1, float v1) override {
        if (!img) return;
        if (ImTextureData* t = tex_(img))
            dl_->AddImage(t->GetTexRef(), ImVec2(x_ + x0, y_ + y0), ImVec2(x_ + x1, y_ + y1), ImVec2(u0, v0), ImVec2(u1, v1), im_color(tint));
    }
    float px_per_mm() const override { return px_mm_; }
    void text(float x, float y, uint32_t rgba, const char* s, float size) override {
        dl_->AddText(ImGui::GetFont(), size > 0.f ? size : ImGui::GetFontSize(), ImVec2(x_ + x, y_ + y), im_color(rgba), s);
    }
    float text_width(const char* s, float size) const override {
        return ImGui::GetFont()->CalcTextSizeA(size > 0.f ? size : ImGui::GetFontSize(), FLT_MAX, 0.f, s).x;
    }
    void convex(const float (*points)[2], int n, uint32_t rgba) override {
        for (int i = 0; i < n; ++i) dl_->PathLineTo(ImVec2(x_ + points[i][0], y_ + points[i][1]));
        dl_->PathFillConvex(im_color(rgba));
    }

private:
    TexFn tex_;
    ImDrawList* dl_;
    float x_, y_, w_, h_, scale_, px_mm_;
};

}  // namespace

void Overlay::set_game_layer(const GameLayer& layer) {
    impl_->layer_active.store(layer.active);
    impl_->layer_draw.store(layer.draw);
}

void Overlay::set_picture_rect(float x, float y, float w, float h) {
    Impl& s = *impl_;
    if (!(w > 0.f) || !(h > 0.f)) return;
    s.pic_x.store(x, std::memory_order_relaxed);
    s.pic_y.store(y, std::memory_order_relaxed);
    s.pic_w.store(w, std::memory_order_relaxed);
    s.pic_h.store(h, std::memory_order_relaxed);
}

void Overlay::set_window_height_mm(float mm) { impl_->win_mm.store(mm > 0.f ? mm : 0.f, std::memory_order_relaxed); }

ImTextureData* Overlay::Impl::layer_texture(const std::shared_ptr<const notices::Image>& img) {
    for (const NoticeTexRef& n : layer_tex)
        if (n.img == img) return n.tex;
    if (img->w <= 0 || img->h <= 0 || img->rgba.size() != static_cast<size_t>(img->w) * img->h * 4) return nullptr;
    auto* tex = IM_NEW(ImTextureData)();
    tex->Create(ImTextureFormat_RGBA32, img->w, img->h);
    std::memcpy(tex->GetPixels(), img->rgba.data(), img->rgba.size());
    ImGui::RegisterUserTexture(tex);
    layer_tex.push_back(NoticeTexRef{img, tex});
    return tex;
}

void Overlay::Impl::free_layer_textures() {
    ImGuiContext* prev = ImGui::GetCurrentContext();
    ImGui::SetCurrentContext(imgui);
    for (NoticeTexRef& n : layer_tex) {
        ImGui::UnregisterUserTexture(n.tex);
        IM_DELETE(n.tex);
    }
    layer_tex.clear();
    ImGui::SetCurrentContext(prev);
}

bool Overlay::Impl::layer_wanted() const {
    bool (*active)() = layer_active.load(std::memory_order_relaxed);
    return active && layer_draw.load(std::memory_order_relaxed) && active();
}

float Overlay::Impl::px_per_mm(const FrameInfo& f) {
    const float mm = win_mm.load(std::memory_order_relaxed);
    const float fh = static_cast<float>(f.extent.height);
    const float px_mm = mm > 0.f ? fh / mm : pic_h.load(std::memory_order_relaxed) * fh / 64.f;   // fallback: a 64 mm tall picture (a 6.1 inch phone's 1080 px is about 63 mm)
    if (px_mm != mm_logged) {
        mm_logged = px_mm;
        NXLOG_I(overlay_detail::kTag, "game layer %.2f px per mm (%s)", px_mm, mm > 0.f ? "window" : "fallback");
    }
    return px_mm;
}

void Overlay::Impl::draw_game_layer(const FrameInfo& f) {
    void (*draw)(OverlayCanvas&) = layer_draw.load(std::memory_order_relaxed);
    if (!draw) return;
    const float fw = static_cast<float>(f.extent.width), fh = static_cast<float>(f.extent.height);
    const float x = pic_x.load(std::memory_order_relaxed) * fw, y = pic_y.load(std::memory_order_relaxed) * fh;
    const float w = pic_w.load(std::memory_order_relaxed) * fw, h = pic_h.load(std::memory_order_relaxed) * fh;
    ImDrawList* dl = ImGui::GetBackgroundDrawList();
    dl->PushClipRect(ImVec2(x, y), ImVec2(x + w, y + h), true);
    const float px_mm = px_per_mm(f);
    Canvas c([this](const std::shared_ptr<const notices::Image>& i) { return layer_texture(i); }, dl, x, y, w, h, std::max(1.f, fh / 1080.f), px_mm);   // line thickness grows with the frame like the overlay's text
    draw(c);
    dl->PopClipRect();
}

}  // namespace nxrt::gfx
