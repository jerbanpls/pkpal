// SPDX-License-Identifier: GPL-3.0-or-later
// Game layer, touch mode 2: the places of the port's own controls (pkp_touch_layout.h).
// The picture's UI plane is placed as the game does (ui/pkp_menu_picture.h: at full height in a wider picture, at full width in a narrower
// one); the controls sit in picture heights, sized in mm and kept kSpaceMm from the picture's edge and from each other. Shapes of the right
// hand's group (Action, Jump, Pick Up, Sprint, Bag):
//   corner  a picture so much wider than 16:9 that Action fits beside the game's move wheel: Action in the bottom right corner, Jump above it,
//           Pick Up and Sprint in an arc over the wheel (over_wheel keeps them clear of it)
//   column  16:9 and pictures a little wider or narrower: Action above the wheel, Jump above Action, Pick Up and Sprint to its left
//   row     a narrower picture whose bottom band holds Action under the wheel: one row in the band; two on a narrow screen (a phone held upright), so
//           the left thumb keeps its stick area
// Menu is in the top right corner. Emote and Photo are on the left edge under it, in a wide picture's side band; without a band they go
// side by side below the game's habitat panel (top left of the UI plane), in a narrower picture into the top band.
// Player's layout: per picture shape (wider than 16:9, 16:9, taller) and button an offset in picture heights from the automatic place and a
// size factor, applied last. A button with no entry keeps the automatic place.
#include "input/pkp_touch_layout.h"
#include "core/pkp_settings.h"
#include "input/pkp_touch_move.h"
#include "ui/pkp_menu_picture.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include "nxrt/log.h"

namespace nxrt::games::pkp::touch_layout {
namespace {

// kMmSmall: Emote and Photo, 9 mm like Menu (8 mm was under a thumb's 9 mm target; physical mm, from the screen's dpi)
constexpr float kMmAction = 13.f, kMmActionBand = 12.f, kMmJump = 10.5f, kMmPickUp = 10.f, kMmSprint = 10.f, kMmBag = 9.5f, kMmMenu = 9.f,
                kMmSmall = 9.f, kMmMove = 13.f;
constexpr float kSpaceMm = 2.f;               // between hit circles and from the picture's edge
constexpr float kBandMmForBigAction = 17.f;   // a band at least this wide takes the 13 mm Action
constexpr float kMmWheelTouch = 1.f;          // Action may reach this far into the wheel's circle (its drawn disc is smaller than its hit circle)
constexpr float kMoveCanvasX = 1723.f, kMoveCanvasY = 949.f;   // the move wheel's centre when its rectangle is not known
constexpr float kMoveTopAbove = 114.f;        // canvas px from the wheel's centre to the wheel's top (835 at 949)
constexpr float kWheelRadius = 180.f;         // canvas px: the wheel's drawn circle, its centre kWheelBelow under its button's
constexpr float kWheelBelow = kWheelRadius - kMoveTopAbove;
constexpr float kPanelBottom = 305.f;         // canvas px: the habitat panel's lower edge (top left, x 0..510)
constexpr float kWide = 16.f / 9.f, kKindTol = 0.02f;
constexpr float kMinMm = 9.f, kMinActionMm = 10.f;   // a scaled button is never smaller than this (Action: kMinActionMm)
constexpr float kScaleStep = 0.05f, kMinScale = 0.7f;

constexpr const char* kNames[kIds] = {"action", "jump", "pickup", "bag", "menu", "emote", "photo", "sprint", "move"};

std::atomic<bool> g_menu_left{false};

// ---- the player's layout ----
constexpr size_t kShapes = 3;
constexpr char kShapeTag[kShapes] = {'w', 'n', 't'};
constexpr float kUserMinScale = 0.6f, kUserMaxScale = 1.8f, kUserMaxOffset = 3.f;
struct Slot {
    std::atomic<bool> set{false};
    std::atomic<float> dx{0.f}, dy{0.f}, scale{1.f};
};
Slot g_user[kShapes][kButtons];
std::atomic<uint32_t> g_gen{0};
uint32_t g_seen = 0;   // main thread: settings::generation() when the text was last read
bool g_read = false;

size_t shape_of(float aspect) { return aspect > kWide + kKindTol ? 0 : aspect < kWide - kKindTol ? 2 : 1; }

// Writes a slot when it differs (the presenting thread reads the slots every frame). True: it changed.
bool store(Slot& s, bool set, float dx, float dy, float scale) {
    if (s.set.load() == set && s.dx.load() == dx && s.dy.load() == dy && s.scale.load() == scale) return false;
    s.dx.store(dx), s.dy.store(dy), s.scale.store(scale), s.set.store(set);
    return true;
}

// "@w jump:0.031:-0.042:1.10 sprint:0.0:0.1:1.0 @n ...": what it cannot read is ignored.
void read_text(const std::string& text) {
    struct Entry { bool set = false; float v[3] = {0.f, 0.f, 1.f}; } in[kShapes][kButtons];
    size_t shape = kShapes, at = 0;
    while (at < text.size()) {
        const size_t begin = text.find_first_not_of(" \t", at);
        if (begin == std::string::npos) break;
        at = std::min(text.find_first_of(" \t", begin), text.size());
        const std::string tok = text.substr(begin, at - begin);
        if (tok[0] == '@') {
            shape = tok.size() == 2 ? static_cast<size_t>(std::find(kShapeTag, kShapeTag + kShapes, tok[1]) - kShapeTag) : kShapes;
            continue;
        }
        const size_t colon = tok.find(':');
        if (shape == kShapes || colon == std::string::npos) continue;
        const size_t id = static_cast<size_t>(std::find_if(kNames, kNames + kButtons, [&](const char* n) { return tok.compare(0, colon, n) == 0; }) - kNames);
        if (id == kButtons) continue;
        Entry e;
        const char* p = tok.c_str() + colon;
        int n = 0;
        for (; n < 3 && *p == ':'; ++n) {
            char* end = nullptr;
            e.v[n] = std::strtof(p + 1, &end);
            if (end == p + 1 || !std::isfinite(e.v[n])) break;
            p = end;
        }
        if (n != 3 || *p) continue;
        e.set = true;
        e.v[0] = std::clamp(e.v[0], -kUserMaxOffset, kUserMaxOffset);
        e.v[1] = std::clamp(e.v[1], -kUserMaxOffset, kUserMaxOffset);
        e.v[2] = std::clamp(e.v[2], kUserMinScale, kUserMaxScale);
        in[shape][id] = e;
    }
    bool changed = false;
    for (size_t s = 0; s < kShapes; ++s)
        for (size_t i = 0; i < kButtons; ++i) changed |= store(g_user[s][i], in[s][i].set, in[s][i].v[0], in[s][i].v[1], in[s][i].v[2]);
    if (changed) g_gen.fetch_add(1, std::memory_order_relaxed);
}

std::string write_text() {
    std::string out;
    for (size_t s = 0; s < kShapes; ++s) {
        bool any = false;
        for (size_t i = 0; i < kButtons; ++i) {
            const Slot& u = g_user[s][i];
            if (!u.set.load()) continue;
            char buf[96];
            std::snprintf(buf, sizeof buf, " %s:%.4f:%.4f:%.2f", kNames[i], static_cast<double>(u.dx.load()), static_cast<double>(u.dy.load()),
                          static_cast<double>(u.scale.load()));
            if (!any) out += out.empty() ? "@" : " @", out += kShapeTag[s], any = true;
            out += buf;
        }
    }
    return out;
}

// c resized and moved to x, y, never under kMinMm and always whole inside the picture.
Circle fitted(const Circle& c, float aspect, float mm_per_height, float x, float y, float scale) {
    const float r = std::min(std::max(c.r * scale, 0.5f * kMinMm / mm_per_height), 0.5f * std::min(aspect, 1.f));
    return {std::clamp(x, r, std::max(r, aspect - r)), std::clamp(y, r, std::max(r, 1.f - r)), r};
}

}  // namespace

const char* name(Id id) { return kNames[static_cast<size_t>(id)]; }

void counter_top_right(bool on) {
    if (g_menu_left.exchange(on) != on) g_gen.fetch_add(1, std::memory_order_relaxed);
}

void automatic(float aspect, float mm_per_height, const float move_hud[4], Circle out[kIds]) {
    const float k = 1.f / mm_per_height;   // picture heights per mm
    const bool narrow = menu_picture::narrow(aspect);
    const float s = narrow ? aspect / menu_picture::kCanvasW : 1.f / menu_picture::kCanvasH;   // heights per canvas px
    const float ox = narrow ? 0.f : (aspect - menu_picture::kCanvasW * s) * 0.5f;              // the canvas origin in the picture
    const float oy = narrow ? (1.f - menu_picture::kCanvasH * s) * 0.5f : 0.f;
    const bool tall = aspect < kWide - kKindTol;
    const float G = kSpaceMm * k, M = G;
    const auto set = [&](Id id, float x, float y, float d) { out[static_cast<size_t>(id)] = {x, y, d * 0.5f}; };

    // the game's move wheel: the circle its swipes and pills hang on, and the drawn wheel the others keep clear of
    const float mcx = move_hud ? (move_hud[0] + move_hud[2]) * 0.5f : kMoveCanvasX, mcy = move_hud ? (move_hud[1] + move_hud[3]) * 0.5f : kMoveCanvasY;
    const float move_x = ox + mcx * s, move_top = oy + (mcy - kMoveTopAbove) * s;
    const float wheel_y = oy + (mcy + kWheelBelow) * s, wheel_r = kWheelRadius * s;
    set(Id::Move, move_x, oy + mcy * s, kMmMove * k);
    // y, raised until a circle of diameter d at x is G clear of the drawn wheel
    const auto over_wheel = [&](float x, float y, float d) {
        const float reach = wheel_r + d * 0.5f + G, dx = std::fabs(x - move_x);
        return dx < reach ? std::min(y, wheel_y - std::sqrt(reach * reach - dx * dx)) : y;
    };

    // Menu in the top right corner: the top left is the overlay's frame rate / diagnostics panel, whose rectangle shared code does not
    // publish; the counter moved to the top right sends Menu to that free top left slot
    const float mn = kMmMenu * k, sm = kMmSmall * k;
    const bool menu_left = g_menu_left.load(std::memory_order_relaxed);
    set(Id::Menu, menu_left ? M + mn * 0.5f : aspect - M - mn * 0.5f, M + mn * 0.5f, mn);
    const float under_menu = M + mn + G + sm * 0.5f;
    const bool band_left = tall ? oy >= under_menu + sm + G + sm * 0.5f : ox >= M + sm;   // the left edge under Menu's row is free of the UI plane
    for (int i = 0; i < 2; ++i) {
        const Id id = i ? Id::Photo : Id::Emote;
        const float step = static_cast<float>(i) * (sm + G);
        if (band_left) set(id, M + mn * 0.5f, under_menu + step, sm);
        else if (tall && oy >= M + mn) set(id, under_menu + step, M + mn * 0.5f, sm);   // the top band
        else set(id, M + sm * 0.5f + step, oy + kPanelBottom * s + G + sm * 0.5f, sm);
    }

    // The right-hand buttons, at scale f of their sizes (never below 9 mm, Action 10 mm): a column that does not fit at full size is tried
    // smaller until it does.
    const float act_mm = tall || aspect <= kWide + kKindTol || ox * mm_per_height >= kBandMmForBigAction ? kMmAction : kMmActionBand;
    const float corner = M + act_mm * k * 0.5f;   // Action's centre from both edges in the corner
    const bool in_corner = !tall && std::hypot(aspect - corner - move_x, 1.f - corner - wheel_y) >= wheel_r + act_mm * k * 0.5f - kMmWheelTouch * k;
    const bool row = tall && 1.f - M - act_mm * k >= wheel_y + wheel_r - kMmWheelTouch * k;   // under the wheel, which reaches below the UI plane
    float f = 1.f;
    for (;; f -= kScaleStep) {
        const auto sz = [&](float mm, float lo) { return std::max(mm * f, std::min(mm, lo)) * k; };
        const float a = sz(act_mm, kMinActionMm), j = sz(kMmJump, kMinMm), p = sz(kMmPickUp, kMinMm), b = sz(kMmBag, kMinMm), sp = sz(kMmSprint, kMinMm);
        const float ax = aspect - M - a * 0.5f;
        float ay = 1.f - M - a * 0.5f, jx = ax, jy, px, py, spx, spy, bx = aspect - M - b * 0.5f, by;
        bool fits = true;
        if (in_corner) {
            jy = ay - a * 0.5f - G - j * 0.5f;
            px = jx - j * 0.5f - 1.5f * G - p * 0.5f;
            py = over_wheel(px, jy, p);
            spx = px - p * 0.5f - G - sp * 0.5f;
            spy = over_wheel(spx, py, sp);
        } else if (row) {
            jx = ax - a * 0.5f - G - j * 0.5f;
            jy = ay;
            px = jx - j * 0.5f - G - p * 0.5f;
            py = ay;
            spx = px - p * 0.5f - G - sp * 0.5f;
            spy = ay;
            const float second = a + G + std::max(p, sp);   // the second row's top above the first row's foot
            if (spx - sp * 0.5f < touch_move::kStickZoneU * aspect && oy >= M + second) {   // it would reach into the stick's area: Pick Up and Sprint above
                px = ax, spx = jx;
                py = spy = 1.f - M - second + std::max(p, sp) * 0.5f;
            }
        } else {
            ay = move_top - G - a * 0.5f;
            jy = ay - a * 0.5f - G - j * 0.5f;
            px = ax - a * 0.5f - 1.5f * G - p * 0.5f;
            py = ay;
            spx = px - p * 0.5f - G - sp * 0.5f;
            spy = ay;
        }
        if (row) by = move_top - G - b * 0.5f;
        else {
            by = jy - j * 0.5f - 3.f * G - b * 0.5f;
            if (by - b * 0.5f < M) by = M + b * 0.5f;   // no room above the column: the top right corner
            if (!menu_left && by - b * 0.5f < M + mn + G) bx -= mn + G;   // beside Menu (top right)
            fits = jy - j * 0.5f >= M && by + b * 0.5f <= jy - j * 0.5f - G + 1e-4f;
        }
        if (fits || f - kScaleStep < kMinScale) {
            set(Id::Action, ax, ay, a);
            set(Id::Jump, jx, jy, j);
            set(Id::PickUp, px, py, p);
            set(Id::Sprint, std::max(spx, M + sp * 0.5f), spy, sp);
            set(Id::Bag, bx, by, b);
            break;
        }
    }
    static std::atomic<float> logged{1.f};   // a smaller column is logged once per scale
    if (f < 1.f && logged.exchange(f) != f) NXLOG_W("touch", "touch controls: the column does not fit at full size, drawn at %.0f %%", f * 100.f);
    else if (f >= 1.f) logged.store(1.f);
}

void place_all(float aspect, float mm_per_height, const float move_hud[4], Circle out[kIds]) {
    automatic(aspect, mm_per_height, move_hud, out);
    const size_t s = shape_of(aspect);
    for (size_t i = 0; i < kButtons; ++i)
        if (const Slot& u = g_user[s][i]; u.set.load(std::memory_order_relaxed))
            out[i] = fitted(out[i], aspect, mm_per_height, out[i].x + u.dx.load(std::memory_order_relaxed), out[i].y + u.dy.load(std::memory_order_relaxed),
                            u.scale.load(std::memory_order_relaxed));
}

void frame() {
    const uint32_t gen = settings::generation();
    if (g_read && gen == g_seen) return;
    g_read = true;
    g_seen = gen;
    read_text(settings::get_str(settings::Key::TouchLayout));
}

uint32_t generation() { return g_gen.load(std::memory_order_relaxed); }

void put(Id id, float aspect, float mm_per_height, const float move_hud[4], float x, float y, float scale) {
    Circle autos[kIds];
    automatic(aspect, mm_per_height, move_hud, autos);
    const Circle& a = autos[static_cast<size_t>(id)];
    // no factor below the one that gives the least size: Smaller pressed on would else have to be undone press by press
    scale = std::clamp(scale, std::clamp(0.5f * kMinMm / mm_per_height / a.r, kUserMinScale, 1.f), kUserMaxScale);
    const Circle c = fitted(a, aspect, mm_per_height, x, y, scale);
    if (store(g_user[shape_of(aspect)][static_cast<size_t>(id)], true, std::clamp(c.x - a.x, -kUserMaxOffset, kUserMaxOffset),
              std::clamp(c.y - a.y, -kUserMaxOffset, kUserMaxOffset), scale))
        g_gen.fetch_add(1, std::memory_order_relaxed);
}

float scale_of(Id id, float aspect) { return g_user[shape_of(aspect)][static_cast<size_t>(id)].scale.load(); }

void clear(float aspect) {
    for (Slot& s : g_user[shape_of(aspect)]) store(s, false, 0.f, 0.f, 1.f);
    g_gen.fetch_add(1, std::memory_order_relaxed);
}

void save() {
    const std::string t = write_text();
    settings::set_str(settings::Key::TouchLayout, t);
    g_seen = settings::generation();   // this write is already in force: no reading it back
    NXLOG_I("touch", "touch layout: saved \"%s\"", t.c_str());
}

}  // namespace nxrt::games::pkp::touch_layout
