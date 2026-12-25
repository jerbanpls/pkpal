// SPDX-License-Identifier: GPL-3.0-or-later
// SDL3 platform layer: a window at a place the caller chooses (platform.h: display_work_area, display_bounds, place_window,
// window_rect, keep_window_in_view, set_window_focusable). Split screen keeps its windows this way (src/gfx/play/play_split.cpp). The window is platform.cpp's, reached
// through native_window(); same thread as everything else in the platform layer.
#include "nxrt/platform.h"

#include <SDL3/SDL.h>

#include <algorithm>

#include "nxrt/log.h"

namespace nxrt::platform {
namespace {

constexpr const char* kTag = "platform";

SDL_Window* window() { return static_cast<SDL_Window*>(native_window()); }

// The display of that number (0: the primary one), 0 for a bad number.
SDL_DisplayID display_id(int number) {
    if (number == 0) return SDL_GetPrimaryDisplay();
    SDL_DisplayID id = 0;
    int n = 0;
    if (SDL_DisplayID* ids = SDL_GetDisplays(&n)) {   // the system's order, as display_count and display_name number them
        if (number >= 1 && number <= n) id = ids[number - 1];
        SDL_free(ids);
    }
    return id;
}

// One of SDL's rectangles of a display (SDL_GetDisplayBounds, SDL_GetDisplayUsableBounds).
bool display_rect(int number, bool (*get)(SDL_DisplayID, SDL_Rect*), Rect* out) {
    if (!out) return false;
    const SDL_DisplayID id = display_id(number);
    SDL_Rect r{};
    if (!id || !get(id, &r) || r.w <= 0 || r.h <= 0) return false;
    *out = {r.x, r.y, r.w, r.h};
    return true;
}

}  // namespace

bool display_work_area(int number, Rect* out) { return display_rect(number, &SDL_GetDisplayUsableBounds, out); }

bool display_bounds(int number, Rect* out) { return display_rect(number, &SDL_GetDisplayBounds, out); }

bool place_window(const Rect& r) {
    SDL_Window* w = window();
    if (!w || r.w <= 0 || r.h <= 0) return false;
    if (fullscreen_mode() != FullscreenMode::Windowed && !set_fullscreen(FullscreenMode::Windowed)) return false;
    if (SDL_GetWindowFlags(w) & (SDL_WINDOW_MAXIMIZED | SDL_WINDOW_MINIMIZED)) SDL_RestoreWindow(w);
    // Whether this window system lets a window choose its position is asked with the position it has, before anything changes (SDL's
    // Wayland back end refuses every position).
    int x = 0, y = 0;
    if (!SDL_GetWindowPosition(w, &x, &y) || !SDL_SetWindowPosition(w, x, y)) {
        NXLOG_W(kTag, "place_window(%d,%d %dx%d): the window system places windows itself: %s", r.x, r.y, r.w, r.h, SDL_GetError());
        return false;
    }
    SDL_SetWindowBordered(w, false);
    // A window manager fits each request to the window as it is at that moment: KWin keeps a window that still has its old, larger size
    // inside the work area (so it left the lower half), and limits a new size to the display the window is on (so a window coming from
    // a narrower display stayed narrower). One pass gets the display and the size right, the second the position.
    for (int pass = 0; pass < 2; ++pass) {
        if (!SDL_SetWindowPosition(w, r.x, r.y)) NXLOG_W(kTag, "place_window: position %d,%d refused: %s", r.x, r.y, SDL_GetError());
        if (!SDL_SetWindowSize(w, r.w, r.h)) NXLOG_W(kTag, "place_window: size %dx%d refused: %s", r.w, r.h, SDL_GetError());
        SDL_SyncWindow(w);
        Rect now;
        if (window_rect(&now) && now == r) break;
    }
    return true;
}

bool window_rect(Rect* out) {
    SDL_Window* w = window();
    if (!w || !out) return false;
    Rect r;
    if (!SDL_GetWindowPosition(w, &r.x, &r.y) || !SDL_GetWindowSize(w, &r.w, &r.h)) return false;
    *out = r;
    return true;
}

void keep_window_in_view() {
    SDL_Window* w = window();
    if (!w) return;
    SDL_SyncWindow(w);
    constexpr SDL_WindowFlags kNoFrame = SDL_WINDOW_FULLSCREEN | SDL_WINDOW_MAXIMIZED | SDL_WINDOW_MINIMIZED | SDL_WINDOW_BORDERLESS | SDL_WINDOW_HIDDEN;
    int top = 0, left = 0, bottom = 0, right = 0;
    SDL_Rect area{};
    Rect now;
    // Wayland tells no frame and takes no position: its window system keeps windows in view itself.
    if ((SDL_GetWindowFlags(w) & kNoFrame) || !SDL_GetWindowBordersSize(w, &top, &left, &bottom, &right) ||
        !SDL_GetDisplayUsableBounds(SDL_GetDisplayForWindow(w), &area) || !window_rect(&now) || now.w <= 0 || now.h <= 0) return;
    const int room_w = area.w - left - right, room_h = area.h - top - bottom;
    if (room_w <= 0 || room_h <= 0) return;
    const double scale = std::min({1.0, static_cast<double>(room_w) / now.w, static_cast<double>(room_h) / now.h});
    Rect r = now;
    r.w = static_cast<int>(now.w * scale);
    r.h = static_cast<int>(now.h * scale);
    r.x = std::clamp(now.x, area.x + left, area.x + left + room_w - r.w);
    r.y = std::clamp(now.y, area.y + top, area.y + top + room_h - r.h);
    if (r == now) return;
    if (!SDL_SetWindowSize(w, r.w, r.h) || !SDL_SetWindowPosition(w, r.x, r.y)) {
        NXLOG_W(kTag, "keep_window_in_view: %d,%d %dx%d refused: %s", r.x, r.y, r.w, r.h, SDL_GetError());
        return;
    }
    NXLOG_I(kTag, "window %dx%d at %d,%d did not fit the screen: now %dx%d at %d,%d", now.w, now.h, now.x, now.y, r.w, r.h, r.x, r.y);
}

void set_window_focusable(bool on) {
    SDL_Window* w = window();
    if (w && !SDL_SetWindowFocusable(w, on)) NXLOG_W(kTag, "set_window_focusable(%d) failed: %s", on ? 1 : 0, SDL_GetError());
}

}  // namespace nxrt::platform
