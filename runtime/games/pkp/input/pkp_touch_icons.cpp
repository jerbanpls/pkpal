// SPDX-License-Identifier: GPL-3.0-or-later
// Touch input, the icons mode 2 draws (pkp_touch_icons.h).
#include "input/pkp_touch_icons.h"
#include "input/pkp_touch_icons_data.h"

#include <memory>

namespace nxrt::games::pkp::touch_icons {
namespace {

// The coverage atlas as a white image with alpha = coverage, made on first use.
const std::shared_ptr<const notices::Image>& atlas() {
    static const std::shared_ptr<const notices::Image> img = [] {
        auto im = std::make_shared<notices::Image>();
        im->w = kWidth;
        im->h = kHeight;
        im->rgba.resize(static_cast<size_t>(im->w) * im->h * 4);
        for (size_t i = 0; i < static_cast<size_t>(im->w) * im->h; ++i) {
            im->rgba[i * 4] = im->rgba[i * 4 + 1] = im->rgba[i * 4 + 2] = 255;
            im->rgba[i * 4 + 3] = kCoverage[i];
        }
        return std::shared_ptr<const notices::Image>(std::move(im));
    }();
    return img;
}

}  // namespace

void draw(gfx::OverlayCanvas& c, Icon icon, float x, float y, float s, uint32_t tint) {
    if (icon == Icon::None) return;
    const float cell = static_cast<float>(kCell);
    const int i = static_cast<int>(icon), cx = i % kCols, cy = i / kCols;
    c.image(atlas(), x - s, y - s, x + s, y + s, tint, static_cast<float>(cx) * cell / kWidth, static_cast<float>(cy) * cell / kHeight,
            static_cast<float>(cx + 1) * cell / kWidth, static_cast<float>(cy + 1) * cell / kHeight);
}

}  // namespace nxrt::games::pkp::touch_icons
