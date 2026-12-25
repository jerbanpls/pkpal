// SPDX-License-Identifier: GPL-3.0-or-later
// A layer the game draws over its own picture (debug views): lines, rectangle outlines, filled panels and text. Coordinates are pixels of the
// game's picture rectangle as it is on screen (the letterbox bars left out): 0, 0 is its top left corner, width() x height() its size, so a
// point the game projects to its picture lands where the picture shows it whatever the window shape. Drawing outside the rectangle is
// clipped to it. Colours are 0xRRGGBBAA.
//
// The overlay owns the canvas (overlay.h Overlay::set_game_layer): it asks the layer's active() once per presented frame and, when true, calls
// draw() with the canvas inside its frame, under the menu and the prompts. Both run on the overlay's presenting thread, not the game's: the
// layer reads what it draws from state it published from the game thread itself. The layer is drawn into screenshots too.
#pragma once
#include <cstdint>
#include <memory>

#include "nxrt/notices.h"

namespace nxrt::gfx {

class OverlayCanvas {
public:
    virtual ~OverlayCanvas() = default;
    virtual float width() const = 0;          // the picture rectangle, pixels
    virtual float height() const = 0;
    virtual float line_height() const = 0;    // a line of text, pixels (the overlay's text scales with the frame)
    virtual void line(float x0, float y0, float x1, float y1, uint32_t rgba, float thickness = 1.f) = 0;
    // outline / filled rectangle; radius > 0 rounds the corners (half the shorter side: a circle or a pill)
    virtual void rect(float x0, float y0, float x1, float y1, uint32_t rgba, float thickness = 1.f, float radius = 0.f) = 0;
    virtual void fill(float x0, float y0, float x1, float y1, uint32_t rgba, float radius = 0.f) = 0;
    // an arc stroke: radians, 0 = right, clockwise on screen (y grows down)
    virtual void arc(float cx, float cy, float r, float a0, float a1, uint32_t rgba, float thickness) = 0;
    // a picture (u0, v0 .. u1, v1 of it) tinted by `tint`; one texture per image object (the pointer is the key, the canvas keeps the image
    // until the overlay shuts down), made on first use
    virtual void image(const std::shared_ptr<const notices::Image>& img, float x0, float y0, float x1, float y1, uint32_t tint = 0xffffffff,
                       float u0 = 0.f, float v0 = 0.f, float u1 = 1.f, float v1 = 1.f) = 0;
    // pixels of the frame per millimetre of the screen: the window's published height in mm (Overlay::set_window_height_mm) when there is one,
    // else the picture's height over 64 mm
    virtual float px_per_mm() const = 0;
    // x, y = the top left of the first line; '\n' starts a line. size: the line's height in pixels (0: line_height())
    virtual void text(float x, float y, uint32_t rgba, const char* s, float size = 0.f) = 0;
    virtual float text_width(const char* s, float size = 0.f) const = 0;
    // a filled convex shape, its n points in clockwise order on screen
    virtual void convex(const float (*points)[2], int n, uint32_t rgba) = 0;
};

// The game's layer: active() says whether there is anything to draw this frame (false or null: the overlay does no work for it).
struct GameLayer {
    bool (*active)() = nullptr;
    void (*draw)(OverlayCanvas& c) = nullptr;
};

}  // namespace nxrt::gfx
