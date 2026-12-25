// SPDX-License-Identifier: GPL-3.0-or-later
// Game layer, native touch: press feedback (pkp_touch_feedback.h).
// The highlight is a dark press: a soft lilac-black veil grows from the finger's point over
// kGrowNs until it fills the entry's shape, stays while the finger is down and fades out over kFadeNs after the lift. Lists and slots
// get it on top of the game's own cursor, which moves to the entry as before.
// The shape is the entry's rectangle (touch_map::Where x0..y1, canvas pixels of the 1920 x 1080 UI plane) inset by kInsetPx on every
// side, rounded (a prompt, a page button or a round slot: half its shorter side, a pill or a circle; any other entry kRadiusPx), with
// a feathered edge kFeatherPx wide inside the inset: a rectangle a few pixels off the drawn button never darkens past it and never
// shows a line. The canvas draws no gradient and clips only to rectangles, so the feather is kLayers rounded fills, each kFeatherPx /
// kLayers smaller than the one before and of the alpha that sums to kAlpha in the middle; the ripple is the same layers over a rounded
// rectangle that goes from a small disc at the finger to the shape: its four edges and its corner radius are interpolated together.
// A rounded rectangle is a rectangle grown by a disc, so the interpolation of two of them is one (the Minkowski blend), and it lies
// inside the shape whenever both ends do: the start disc's centre is the finger kept in the shape's core (the shape shrunk by its
// corner radius) and its radius is at most the shape's, so the ripple never shows past the shape, on round slots and icons too.
// Canvas pixels map to the picture as the hit test maps them back (menu_picture::from_canvas; the overlay canvas is the picture
// rectangle, so its width / height is the picture's aspect), so every size here scales with the UI.
// The Drop guard's hold arc and mode 2's hold ring (pkp_touch_feedback.h hold): a circle of the prompt shape's height round the
// prompt's glyph (touch_map::prompt_glyph: its button icon's centre, a few px right of the pill's left end), stroked kHoldWidth of its
// diameter inside it; the arc in the soft look's accent (146,112,232), the ring in its icon colour (74,74,74, the mode 2 dot's:
// input/pkp_prompt_icons.h kDot), both opaque, over the press's ripple, the ring under the arc.
// Mode 2's prompt icons: a prompt whose key guide label has one meaning (layout::kGuide*Label*: close, confirm, info, favourite, sort,
// settings; the title's Quit Game, ui/pkp_title.h, closes) gets a disc in the icon colour over its glyph's marker and the meaning's
// icon (input/pkp_touch_icons.h, Tabler) in white on it, kIconDisc / kIconSide of the glyph circle. Other prompts keep the per-button
// marker (input/pkp_prompt_icons.cpp). Logged on a change of the set drawn ("prompt icons: ..."), at most once per kIconsLogNs.
// Threads: press / release / frame / hold on the main thread publish the state under a mutex; the presenting thread reads a copy.
#include "ui/pkp_touch_feedback.h"
#include "core/pkp_layout.h"
#include "core/pkp_settings.h"
#include "input/pkp_touch_icons.h"
#include "input/pkp_touch_mode.h"
#include "ui/pkp_menu_picture.h"
#include "ui/pkp_screens.h"
#include "ui/pkp_title.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>

#include "nxrt/frame_limiter.h"
#include "nxrt/log.h"

namespace nxrt::games::pkp::feedback {
namespace {

using touch_map::Hit;

// tuning (canvas pixels at the 1080 p UI plane)
constexpr uint32_t kTint = 0x281e4600;        // 0xRRGGBB00: deep lilac-black (40, 30, 70)
constexpr float kAlpha = 0.20f;               // at full fill, in the middle of the shape
constexpr float kInsetPx = 3.f;               // the shape: the entry's rectangle inset by this on every side
constexpr float kFeatherPx = 4.f;             // its soft edge, inside the inset
constexpr float kRadiusPx = 12.f;             // corner radius of a list entry's shape (prompts and round slots: a pill or a circle)
constexpr int kLayers = 4;                    // fills that make the feather
constexpr float kRippleStart = 0.2f;          // the ripple's half size at the press, of the shape's larger half size
constexpr uint64_t kGrowNs = 150'000'000;     // from the press to the full fill
constexpr uint64_t kFadeNs = 200'000'000;     // the fade after the finger lifts
constexpr int kTapStrength = 1, kDropStrength = 2;   // GameHost::haptic
constexpr uint32_t kArcRgba = 0x9270e8ff;     // the soft look's accent
constexpr uint32_t kRingRgba = 0x4a4a4aff;    // the soft look's icon
// ponytail: thicker than the soft look's 3 % rim so the progress reads on a 35 px glyph circle (a tuning value)
constexpr float kHoldWidth = 0.12f;           // the arc's and the ring's stroke, of the circle's diameter
constexpr float kPi = 3.14159265f;

struct Shown {
    bool on = false;
    float x0 = 0, y0 = 0, x1 = 0, y1 = 0;   // canvas pixels: the shape, inset
    float radius = 0;                       // its corner radius
    float fx = 0, fy = 0;                   // the finger's point, canvas pixels, inside the shape
    uint64_t pressed_ns = 0, released_ns = 0;   // released 0 while the finger is down
};

// A circle round a prompt's glyph, canvas pixels (on false: none).
struct Circle {
    bool on = false;
    float cx = 0, cy = 0, r = 0;
};

constexpr size_t kIcons = 8;   // mode 2's prompt icons at once (a screen shows up to six prompts)
constexpr float kIconDisc = 0.62f, kIconSide = 0.46f;   // of the glyph circle's radius: the disc over the marker, the icon's half side
constexpr uint32_t kIconWhite = 0xf1f1f1ff;   // the soft look's fill
constexpr uint64_t kIconsLogNs = 1'000'000'000;   // "prompt icons" lines at most this often (a prompt flickering fresh / stale)

struct GlyphIcon {
    Circle at;
    touch_icons::Icon icon = touch_icons::Icon::None;
};

// The meaning's icon of a prompt with key guide label `label` and part layout `lay`; None when its label has no single meaning.
touch_icons::Icon icon_of(uint16_t label, uint64_t lay, uint64_t quit) {
    using touch_icons::Icon;
    const auto in = [label](const auto& set) { return std::find(std::begin(set), std::end(set), label) != std::end(set); };
    if ((quit && lay == quit) || in(layout::kGuideCloseLabels)) return Icon::Close;
    if (in(layout::kGuideConfirmLabels)) return Icon::Confirm;
    if (in(layout::kGuideInfoLabels)) return Icon::Info;
    if (label == layout::kGuideFavoriteLabel) return Icon::Favorite;
    if (label == layout::kGuideSortLabel) return Icon::Sort;
    if (label == layout::kGuideSettingsLabel) return Icon::Settings;
    return Icon::None;
}

constexpr size_t kRings = 4;   // mode 2's rings at once: Drop and the prompts whose key guide row asks for a hold (a screen shows one or two)

// The glyph circle of the prompt for key guide action `action` (touch_map::prompt_glyph); none when it is not drawn.
Circle glyph_circle(uint16_t action) {
    float c[3];
    if (!touch_map::prompt_glyph(action, c) || c[2] <= 0.f) return {};
    return {true, c[0], c[1], c[2]};
}

struct State {
    play::GameHost* host = nullptr;
    screens::Top screen{};   // the top screen the highlight was pressed on (main thread)
    std::mutex m;
    Shown shown;
    Circle arc, ring[kRings];          // the hold's arc (its start and length below), mode 2's rings (Drop, the hold prompts)
    GlyphIcon icons[kIcons];           // mode 2's prompt icons
    uint64_t arc_ns = 0, arc_len = 0;
    char icons_line[96] = "";          // main thread: the last "prompt icons" line's list
    uint64_t icons_logged_ns = 0;      // main thread: when it was logged; frames of a change held back by kIconsLogNs are counted
    uint32_t icons_skipped = 0;
};
State g;

void set(const Shown& s) {
    std::lock_guard<std::mutex> lock(g.m);
    g.shown = s;
}

Shown get() {
    std::lock_guard<std::mutex> lock(g.m);
    return g.shown;
}

// Its alpha now: kAlpha while the finger is down, fading to 0 over kFadeNs after it lifted.
float alpha_of(const Shown& s, uint64_t now) {
    if (!s.on) return 0.f;
    if (!s.released_ns) return kAlpha;
    const uint64_t t = now > s.released_ns ? now - s.released_ns : 0;
    return t >= kFadeNs ? 0.f : kAlpha * (1.f - static_cast<float>(t) / kFadeNs);
}

// How far the ripple has grown, 0..1 (eased out).
float grown_of(const Shown& s, uint64_t now) {
    const float t = std::clamp(static_cast<float>(now > s.pressed_ns ? now - s.pressed_ns : 0) / kGrowNs, 0.f, 1.f);
    return 1.f - (1.f - t) * (1.f - t);
}

bool round_entry(const touch_map::Where& w) {
    if (w.hit == Hit::Prompt || w.hit == Hit::PageButton) return true;
    if (w.hit != Hit::Entry) return false;   // item slots, main menu icons and Pokedex cells are discs
    return w.target.family == select::Family::HudPouch || w.target.family == select::Family::MainMenu || w.target.screen == screens::Kind::Bag ||
           (w.target.screen == screens::Kind::Dex && w.target.selector == 0 &&   // a Pokedex cell (a Habitat Dex card is wider than tall)
            std::fabs((w.x1 - w.x0) - (w.y1 - w.y0)) < 0.1f * (w.x1 - w.x0));
}

}  // namespace

void install(play::GameHost* host) {
    g.host = host;
    g.screen = {};
    set({});
    std::lock_guard<std::mutex> lock(g.m);
    g.arc = {};
    std::fill(std::begin(g.ring), std::end(g.ring), Circle{});
}

void remove() {
    g.host = nullptr;
    set({});
    std::lock_guard<std::mutex> lock(g.m);
    g.arc = {};
    std::fill(std::begin(g.ring), std::end(g.ring), Circle{});
}

// One click of the device's vibrator when [pkp] touch_haptics is on (live): GameHost::haptic yields to the game's own rumble.
static void click(int strength) {
    if (g.host && settings::get_bool(settings::Key::TouchHaptics)) g.host->haptic(strength);
}

void press(const touch_map::Where& w, const screens::Top& screen, float u, float v, float aspect) {
    if (w.hit != Hit::Entry && w.hit != Hit::Prompt && w.hit != Hit::PageButton) return;
    g.screen = screen;
    Shown s;
    s.on = true;
    s.x0 = w.x0 + kInsetPx;
    s.y0 = w.y0 + kInsetPx;
    s.x1 = std::max(s.x0, w.x1 - kInsetPx);
    s.y1 = std::max(s.y0, w.y1 - kInsetPx);
    const float half = 0.5f * std::min(s.x1 - s.x0, s.y1 - s.y0);
    s.radius = w.radius >= 0.f ? std::min(w.radius, half) : round_entry(w) ? half : std::min(kRadiusPx, half);
    menu_picture::to_canvas(u, v, aspect, &s.fx, &s.fy);
    s.fx = std::clamp(s.fx, s.x0, s.x1);   // a grown margin's finger lands beside the shape
    s.fy = std::clamp(s.fy, s.y0, s.y1);
    s.pressed_ns = FrameLimiter::now_ns();
    set(s);
    click(kTapStrength);
}

void release() {
    std::lock_guard<std::mutex> lock(g.m);
    if (g.shown.on && !g.shown.released_ns) g.shown.released_ns = FrameLimiter::now_ns();
}

void dropped() {
    click(kDropStrength);
}

void tap(int strength, const char* what) {
    NXLOG_D("touch", "click %s", what);
    click(strength);
}

void frame(const screens::Top& t) {
    Circle ring[kRings];   // mode 2: Drop (the port's guard asks for a hold) and every prompt whose key guide row asks for one
    if (touch_mode::visuals()) {   // one scan for the rings (Drop and the hold prompts); the prompt icons scan below
        float c[kRings][3];
        const size_t n = touch_map::hold_glyphs(layout::kActionDrop, c, kRings);
        for (size_t i = 0; i < n; ++i) ring[i] = {c[i][2] > 0.f, c[i][0], c[i][1], c[i][2]};
    }
    GlyphIcon icons[kIcons];
    char line[sizeof g.icons_line] = "";
    if (touch_mode::visuals()) {
        constexpr size_t kScan = 12;
        float c[kScan][3];
        uint16_t labels[kScan];
        uint64_t lays[kScan];
        const size_t n = touch_map::label_glyphs(c, labels, lays, kScan);
        const uint64_t quit = title_quit_layout();
        size_t k = 0, used = 0;
        for (size_t i = 0; i < n && k < kIcons; ++i) {
            const touch_icons::Icon ic = icon_of(labels[i], lays[i], quit);
            if (ic == touch_icons::Icon::None || c[i][2] <= 0.f) continue;
            icons[k++] = {{true, c[i][0], c[i][1], c[i][2]}, ic};
            if (used < sizeof line)
                used += static_cast<size_t>(std::snprintf(line + used, sizeof line - used, "%s%u:%d", k > 1 ? " " : "", labels[i], static_cast<int>(ic)));
        }
    }
    if (std::strcmp(line, g.icons_line) != 0) {   // a change held back is logged once the limit allows, if it still differs
        const uint64_t now = FrameLimiter::now_ns();
        if (now - g.icons_logged_ns >= kIconsLogNs) {
            NXLOG_I("touch", "prompt icons: %s (label:icon cell; %u frames held back since the last line)", line[0] ? line : "none",
                    g.icons_skipped);
            std::snprintf(g.icons_line, sizeof g.icons_line, "%s", line);
            g.icons_logged_ns = now;
            g.icons_skipped = 0;
        } else {
            ++g.icons_skipped;
        }
    }
    {
        std::lock_guard<std::mutex> lock(g.m);
        std::copy(std::begin(ring), std::end(ring), std::begin(g.ring));
        std::copy(std::begin(icons), std::end(icons), std::begin(g.icons));
    }
    if (!get().on) return;
    if (t.screen != g.screen.screen || t.kind != g.screen.kind) set({});
}

void hold(const touch_map::Where& w, uint64_t hold_ns) {
    const Circle arc = glyph_circle(w.action);
    std::lock_guard<std::mutex> lock(g.m);
    g.arc = arc;
    g.arc_ns = FrameLimiter::now_ns();
    g.arc_len = hold_ns;
}

void hold_end() {
    std::lock_guard<std::mutex> lock(g.m);
    g.arc = {};
}

bool overlay_active() {
    {
        std::lock_guard<std::mutex> lock(g.m);
        if (g.arc.on || std::any_of(std::begin(g.ring), std::end(g.ring), [](const Circle& r) { return r.on; }) ||
            std::any_of(std::begin(g.icons), std::end(g.icons), [](const GlyphIcon& i) { return i.at.on; }))
            return true;
    }
    return alpha_of(get(), FrameLimiter::now_ns()) > 0.f;
}

namespace {

// The press's dark ripple at alpha a, canvas -> overlay pixels x * s + o.
void ripple(gfx::OverlayCanvas& c, const Shown& s, uint64_t now, float a, float ox, float oy, float sx, float sy) {
    // the ripple: from a disc at the finger (kept in the shape's core) to the shape, edges and corner radius blended together
    const float R = s.radius, half = 0.5f * std::max(s.x1 - s.x0, s.y1 - s.y0);
    const float cx = std::clamp(s.fx, s.x0 + R, std::max(s.x0 + R, s.x1 - R)), cy = std::clamp(s.fy, s.y0 + R, std::max(s.y0 + R, s.y1 - R));
    const float r0 = std::min(R, kRippleStart * half);
    const float t = grown_of(s, now), u = 1.f - t;
    const float x0 = u * (cx - r0) + t * s.x0, x1 = u * (cx + r0) + t * s.x1;
    const float y0 = u * (cy - r0) + t * s.y0, y1 = u * (cy + r0) + t * s.y1;
    const float rad = u * r0 + t * R;
    const float layer = 1.f - std::pow(1.f - std::clamp(a, 0.f, 1.f), 1.f / kLayers);
    const uint32_t rgba = kTint | static_cast<uint32_t>(layer * 255.f + 0.5f);
    for (int k = 0; k < kLayers; ++k) {
        const float in = kFeatherPx * static_cast<float>(k) / kLayers;
        const float lx0 = x0 + in, lx1 = x1 - in, ly0 = y0 + in, ly1 = y1 - in;
        if (lx1 <= lx0 || ly1 <= ly0) break;
        const float lr = std::min({std::max(0.f, rad - in), 0.5f * (lx1 - lx0), 0.5f * (ly1 - ly0)});
        c.fill(ox + lx0 * sx, oy + ly0 * sy, ox + lx1 * sx, oy + ly1 * sy, rgba, lr * std::min(sx, sy));
    }
}

}  // namespace

void overlay_draw(gfx::OverlayCanvas& c) {
    Shown s;
    Circle arc, ring[kRings];
    GlyphIcon icons[kIcons];
    uint64_t arc_ns, arc_len;
    {
        std::lock_guard<std::mutex> lock(g.m);
        s = g.shown;
        arc = g.arc;
        std::copy(std::begin(g.icons), std::end(g.icons), std::begin(icons));
        std::copy(std::begin(g.ring), std::end(g.ring), std::begin(ring));
        arc_ns = g.arc_ns;
        arc_len = g.arc_len;
    }
    const uint64_t now = FrameLimiter::now_ns();
    if (c.height() <= 0.f) return;
    const float aspect = c.width() / c.height();
    float ox, oy, kx, ky;   // canvas -> overlay pixels: x * k + o (from_canvas is linear)
    menu_picture::from_canvas(0.f, 0.f, aspect, &ox, &oy);
    menu_picture::from_canvas(1.f, 1.f, aspect, &kx, &ky);
    const float sx = (kx - ox) * c.width(), sy = (ky - oy) * c.height();
    ox *= c.width();
    oy *= c.height();
    const float a = alpha_of(s, now);
    for (const GlyphIcon& i : icons) {   // under the ripple and the rings: a press darkens it, a hold rings it
        if (!i.at.on) continue;
        const float x = ox + i.at.cx * sx, y = oy + i.at.cy * sy, r = i.at.r * std::min(sx, sy), d = kIconDisc * r;
        c.fill(x - d, y - d, x + d, y + d, kRingRgba, d);
        touch_icons::draw(c, i.icon, x, y, kIconSide * r, kIconWhite);
    }
    if (a > 0.f) ripple(c, s, now, a, ox, oy, sx, sy);
    // over it the hold ring and arc: stroke widths are given at 1080 p (the canvas scales them with the frame)
    const float k = std::min(sx, sy), line_scale = std::max(1.f, c.height() / 1080.f);
    const auto stroke = [&](const Circle& o, float a0, float a1, uint32_t rgba) {
        const float r = o.r * k, w = kHoldWidth * 2.f * r;
        c.arc(ox + o.cx * sx, oy + o.cy * sy, r - 0.5f * w, a0, a1, rgba, w / line_scale);
    };
    for (const Circle& r : ring)
        if (r.on) stroke(r, 0.f, 2.f * kPi, kRingRgba);
    if (arc.on && arc_len) {
        const float t = std::clamp(static_cast<float>(now > arc_ns ? now - arc_ns : 0) / static_cast<float>(arc_len), 0.f, 1.f);
        if (t > 0.f) stroke(arc, -0.5f * kPi, -0.5f * kPi + 2.f * kPi * t, kArcRgba);
    }
}

}  // namespace nxrt::games::pkp::feedback
