// SPDX-License-Identifier: GPL-3.0-or-later
// Game layer, touch mode 2's own controls (pkp_touch_controls.h): layout, the soft look, visibility, the presses.
// Press: a control holds the button the game's own action lookup gives for its action (so a swapped Run / Jump setting is followed),
// Emote is D-down and Photo Minus (no action id known). The lookup runs on the game thread every 30 ticks in mode 2 only (outside it
// effective() gives the defaults); the bits are held by the main thread from the finger events, for at least kMinPressNs (a 40 ms
// tap at 20 fps must still be a press the game sees).
// Layout: input/pkp_touch_layout.h.
// Draw: per control, kDrawScale of its hit circle, a shadow disc (3 % of the diameter lower), the fill, the rim ring (2 % of the
// diameter, inside the edge) and the icon of the atlas (white with alpha = coverage, tinted). Action has two states: idle a thin ring with no fill and no
// icon, active (A does something: the interaction cross, a fresh A prompt or an item in hand's put-away prompt, touch_map::a_prompt_fresh) the
// accent fill, a white rim and its icon in white, with one kPulseNs pulse when it becomes active. Move is the game's own widget: a thin
// chevron at each of its edges (the pills' rectangles their hit areas), the ends of its hit area the swipe zone (26 x 13 mm on the wheel's centre, hit() says Move only
// while the game draws the move HUD): a tap on a pill changes to the previous / next move, the centre between them uses the move.
// Move's finger: a swipe (>= 3 mm sideways within 150 ms, twice as far as up or down) starts the game's own move change at the lift when it went
// >= 4 mm (wheel_step below), wherever it landed; another 3 mm move within 150 ms does nothing; a tap or a hold presses effective(1) in
// the centre, on a pill it is accented while held and changes the move once at a lift on it (slid off: nothing). The stick: its base disc at half the
// fill's alpha, the knob as a control without icon.
// Visible: input/pkp_touch_visibility.h (the tick's rule and the game's own HUD), drawn with its fade.
#include "input/pkp_touch_controls.h"
#include "core/pkp_guest.h"
#include "core/pkp_layout.h"
#include "core/pkp_settings.h"
#include "input/pkp_touch_edit.h"
#include "input/pkp_touch_icons.h"
#include "input/pkp_touch_mode.h"
#include "input/pkp_touch_move.h"
#include "input/pkp_touch_move_change.h"
#include "input/pkp_touch_pinch.h"
#include "input/pkp_touch_visibility.h"
#include "ui/pkp_menu_picture.h"
#include "ui/pkp_touch_feedback.h"
#include "ui/pkp_touch_map.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>

#include "nxrt/frame_limiter.h"
#include "nxrt/log.h"

namespace nxrt::games::pkp::touch_controls {

namespace {

constexpr float kMmStickBase = 20.f, kMmStickKnob = 7.f;
constexpr uint64_t kMinPressNs = 100'000'000;   // a press lasts at least this (2 game frames at 20 fps)
constexpr uint64_t kSprintTapNs = 400'000'000;    // Sprint: a finger lifted within this flips it
constexpr uint64_t kMenuHoldNs = 500'000'000;   // Menu held this long: the right stick click (the habitat area beside a home)
constexpr float kHoldWidth = 0.12f;             // Menu's hold arc: its stroke, of the circle's diameter (ui/pkp_touch_feedback.cpp's)
constexpr uint64_t kSwipeWindowNs = 150'000'000;   // Move: a finger that moved sideways within this is a swipe, one still is a hold
constexpr float kSwipeStartMm = 3.f, kSwipeFireMm = 4.f;   // Move: sideways travel that makes it a swipe / that makes the swipe count
constexpr float kMmSwipeW = 26.f;          // Move's swipe zone: this wide, Move's circle high, centred on the wheel's centre
// Move's pills at the swipe zone's ends: this wide and high, kMmPillGap inside the picture and from other circles, none under kMmPillMin;
// kMmCentreHalf: half the use part when the game's centre button is not known
constexpr float kMmPillW = 7.f, kMmPillH = 9.f, kMmPillMin = 4.f, kMmCentreHalf = 3.5f, kMmPillGap = 1.f;
constexpr float kMmPillSlack = 1.5f;       // a pill's hit margin up, down and outward (move_part)
constexpr size_t kPillKey = 13;                 // the pills' inputs: aspect, mm, the layout's generation, move HUD and pouch drawn, their rectangles
constexpr uint32_t kLookupTicks = 30;           // the action lookup is repeated every this many game ticks

// The actions whose button the game's lookup gives (main+0x1126e18), and the Switch default of each until the first lookup.
struct Looked { uint16_t action; play::Act def; };
constexpr Looked kLooked[] = {{6, play::Act::BtnA},   {3, play::Act::BtnR},   {4, play::Act::BtnPlus},
                              {55, play::Act::BtnB},  {153, play::Act::BtnY}, {159, play::Act::BtnX},   {1, play::Act::BtnZR},
                              {layout::kActionChangeMoves, play::Act::BtnL}, {142, play::Act::DpadLeft}, {143, play::Act::DpadRight}};
constexpr size_t kLookedCount = sizeof kLooked / sizeof kLooked[0];

// the soft look, on the game's HUD palette (its move wheel's fill 241 and its prompt text 56, neutral greys): 0xRRGGBBAA
constexpr uint32_t kAccent = 0x9270e8ff;   // the soft look's accent (146,112,232): the pressed rings
constexpr uint32_t kFill = 0xf1f1f1f2, kRing = 0xd6d6d6ff, kIcon = 0x4a4a4aff, kShadow = 0x0000002e;
constexpr float kShadowDrop = 0.03f, kRingWidth = 0.02f, kIconSide = 1.0f;   // of the diameter / the radius
// ponytail: drawn discs this much of their hit circle (lighter next to the game's art; the hit circles keep the thumb minimums)
constexpr float kDrawScale = 0.82f;
constexpr float kPressGrow = 0.06f;        // a pressed button is drawn this much larger, lit in the accent
constexpr uint32_t kNameInk = 0xffffffffu, kNameBack = 0x000000a0u;   // the small names: white on a dark pill
constexpr float kNameGapMm = 0.4f;         // between a disc and its name
constexpr const char* kLabels[size_t(Id::kCount)] = {"Action", "Jump", "Pick Up", "Bag", "Menu", "Emote", "Photo", "Sprint", ""};   // per Id (Move: the game's widget)
constexpr float kChevronH = 0.3f, kChevronW = 0.16f, kChevronStroke = 0.07f;   // Move's chevrons: of the pill's height / width / width
constexpr float kIdleRing = 0.05f;         // Action idle: its ring's width (of the diameter)
constexpr float kIdleEdge = 0.02f, kIdleEdgeAlpha = 0.6f;   // Action idle: the ink line inside its ring (of the diameter; alpha factor)
constexpr uint64_t kPulseNs = 300'000'000; // Action: the pulse when it becomes active
constexpr float kPulseGrow = 0.08f;        // of the radius at the pulse's peak
// The stick's leaf (0xRRGGBBAA; in kAccent while the push runs): its length and half width, and the gap from the ring
constexpr float kLeafMm = 6.5f, kLeafHalfMm = 2.f, kLeafGapMm = 1.2f, kLeafEdgeMm = 0.35f;
constexpr uint32_t kLeaf = 0x6fb35aff, kLeafInk = 0x2f4a2aee;
constexpr float kNameMm = 2.2f;            // the small names' height

using touch_icons::Icon;

constexpr Icon kIcons[size_t(Id::kCount)] = {Icon::Action, Icon::Jump,  Icon::PickUp, Icon::Bag,
                                             Icon::Menu,   Icon::Emote, Icon::Photo,  Icon::Run,  Icon::None};   // per Id (Move: the game's widget)

struct State {
    std::atomic<float> mm_h{64.f}, px_mm{0.f}, pic_w{0.f}, pic_h{0.f};   // the last draw
    std::atomic<bool> active{false};         // frame(): A does something now (Action's look)
    std::atomic<uint32_t> pressed{0};        // held(): bit per Id held down now (the lit look)
    std::atomic<bool> names{true};           // frame(): [pkp] touch_button_names (the small names under the buttons)
    std::atomic<bool> sprint{true};          // the stick at its edge holds Run (a tap on Sprint flips it; on at every start)
    std::atomic<float> pulse{0.f};           // frame(): Action's pulse, 1 when it became active .. 0 kPulseNs later
    uint64_t active_ns = 0;                  // main thread: Action became active then
    std::mutex m;
    bool have_move = false;                  // the move wheel's rectangle (canvas px) of the last frame
    float move[4] = {};
    bool stick = false;                      // set_stick: on, centre and finger (picture fractions)
    float stick_uv[4] = {};
    std::atomic<uint8_t> eff[kLookedCount];  // effective(): the Act of kLooked[i].action at the last lookup (game thread writes)
    uint32_t ticks = 0;                      // game thread: ticks since the start
    enum class Move : uint8_t { Idle, Pending, Swipe, Press, Flick };   // Move's finger: undecided, a swipe, a press (down / lifted below), or moved with no swipe
    // fingers: those down on the control (a second finger keeps it held through the first one's lift and tail); lifted: none is down
    // part: Move only, where it landed: -1 the previous pill, 1 the next pill, 0 the centre
    struct Press { bool down = false, lifted = false; uint8_t fingers = 0; uint64_t until = 0; play::Act act = play::Act::None; Move move = Move::Idle; int8_t part = 0; };
    std::atomic<int8_t> pill_down{0};        // Move: the pill held now (-1 previous, 1 next, 0 none; drawn accented)
    std::atomic<uint64_t> menu_hold{0};      // Menu: when its undecided finger landed (the hold arc from then; 0 none, 1 fired)
    bool menu_fired = false;                 // main thread: Menu's long press fired for menu_finger (the rest of that finger is nothing)
    uint64_t menu_finger = 0;
    float pills[2][4] = {};                  // under m: Move's pills (picture heights) at the last frame's picture shape, for the draw
    bool pill_ok[2] = {};
    float pill_key[kPillKey] = {};           // under m: what the pills were computed from (frame())
    Press press[size_t(Id::kCount)];         // main thread
    play::GameHost* app_host = nullptr;      // main thread, tell_app: the host last told (another one starts over), the value last sent,
    int32_t app_sent = -1;                   // when, and the heartbeats sent since it went hidden
    uint64_t app_ns = 0;
    uint32_t app_beats = 0;
};
State g;

// The button of a control: the looked-up one for the five actions of the game and use move, D-down and Minus for Emote and Photo.
play::Act button_of(Id id) {
    switch (id) {
        case Id::Action: return effective(6);
        case Id::Jump: return effective(3);
        case Id::PickUp: return effective(153);
        case Id::Bag: return effective(159);
        case Id::Menu: return effective(4);
        case Id::Move: return effective(1);
        case Id::Emote: return play::Act::DpadDown;
        case Id::Photo: return play::Act::BtnMinus;
        default: return play::Act::None;
    }
}
void release(Id id, const char* name) {
    State::Press& p = g.press[size_t(id)];
    NXLOG_I("touch", "own: %s -> %s up", name, play::act_info(p.act).name);
    p = {};
}

uint32_t alpha_of(uint32_t rgba, float k) {
    return (rgba & 0xffffff00u) | static_cast<uint32_t>(std::lround(static_cast<float>(rgba & 0xff) * k));
}

// One round control in the soft look at x, y (canvas px), radius r: shadow, fill, rim ring; alpha times k.
void disc(gfx::OverlayCanvas& c, float x, float y, float r, float k, float line_scale) {
    const float d = 2.f * r, drop = kShadowDrop * d, ring = kRingWidth * d;
    c.fill(x - r, y - r + drop, x + r, y + r + drop, alpha_of(kShadow, k), r);
    c.fill(x - r, y - r, x + r, y + r, alpha_of(kFill, k), r);
    c.rect(x - r + ring * 0.5f, y - r + ring * 0.5f, x + r - ring * 0.5f, y + r - ring * 0.5f, alpha_of(kRing, k), ring / line_scale,
           r - ring * 0.5f);
}

// The lit look of a round control: shadow, accent fill, a light rim inside the edge and its icon in light ink.
void lit(gfx::OverlayCanvas& c, Icon icon, float x, float y, float r, float k, float line_scale) {
    const float ring = kRingWidth * 2.f * r, in = ring * 0.5f + kShadowDrop * r;
    c.fill(x - r, y - r + kShadowDrop * 2.f * r, x + r, y + r + kShadowDrop * 2.f * r, alpha_of(kShadow, k), r);
    c.fill(x - r, y - r, x + r, y + r, alpha_of(kAccent, k), r);
    c.rect(x - r + in, y - r + in, x + r - in, y + r - in, alpha_of(kFill, k), ring / line_scale, r - in);
    touch_icons::draw(c, icon, x, y, kIconSide * r * 0.5f, alpha_of(kFill, k));
}

// Action at x, y, radius r. Idle: a soft shadow ring, a thin rim in the fill colour and an ink line inside it (the rim
// alone vanished on snow or sand), nothing inside (not a stick's base and knob). Active: shadow, accent fill, a white rim inside the edge and
// its icon in white (a pointing hand: the old dot under two arcs read as Wi-Fi), grown by the pulse.
void action(gfx::OverlayCanvas& c, float x, float y, float r, float k, float line_scale, bool pressed) {
    const float d = 2.f * r;
    if (!g.active.load(std::memory_order_relaxed) && !pressed) {
        const float ring = kIdleRing * d, in = ring * 0.5f, drop = kShadowDrop * d;
        c.rect(x - r + in, y - r + in + drop, x + r - in, y + r - in + drop, alpha_of(kShadow, k), ring / line_scale, r - in);
        c.rect(x - r + in, y - r + in, x + r - in, y + r - in, alpha_of(kFill, k), ring / line_scale, r - in);
        const float edge = kIdleEdge * d, ein = ring + edge * 0.5f;
        c.rect(x - r + ein, y - r + ein, x + r - ein, y + r - ein, alpha_of(kIcon, kIdleEdgeAlpha * k), edge / line_scale, r - ein);
        return;
    }
    const float p = g.pulse.load(std::memory_order_relaxed);
    r *= 1.f + kPulseGrow * std::sin(3.14159265f * p);
    if (pressed) r *= 1.f + kPressGrow;
    lit(c, kIcons[size_t(Id::Action)], x, y, r, k, line_scale);
}

// The layout of the last published move wheel rectangle at this picture shape; move (optional): that rectangle, false when none.
bool layout_now(float aspect, float mm_per_h, Circle out[size_t(Id::kCount)], float move[4] = nullptr) {
    float m[4];
    bool have;
    {
        std::lock_guard<std::mutex> lock(g.m);
        have = g.have_move;
        std::copy(g.move, g.move + 4, m);
    }
    touch_layout::place_all(aspect, mm_per_h, have ? m : nullptr, out);
    if (move) std::copy(m, m + 4, move);
    return have;
}

// Move's swipe zone (picture heights x0, y0, x1, y1; main thread): kMmSwipeW wide and the circle's height on its centre, cut back to the
// HUD pouch's edge where the pouch reaches into it (on a wide near-square screen at the 64 mm fallback: 130 px of the last slots), so
// a pouch slot's tap is never Move. r: the pouch's rectangle (canvas px), null when it is not drawn.
void swipe_zone(const Circle& m, float aspect, const float* r, float out[4]) {
    const float sw = kMmSwipeW * 0.5f / mm_per_height();
    out[0] = m.x - sw, out[1] = m.y - m.r, out[2] = m.x + sw, out[3] = m.y + m.r;
    float u0, v0, u1, v1;
    if (!r) return;
    menu_picture::from_canvas(r[0], r[1], aspect, &u0, &v0);
    menu_picture::from_canvas(r[2], r[3], aspect, &u1, &v1);
    constexpr float kClear = 1e-3f;   // (a pixel or two)
    if (v0 >= out[3] || v1 <= out[1]) return;
    if (u1 * aspect <= m.x) out[0] = std::max(out[0], u1 * aspect + kClear);
    else if (u0 * aspect >= m.x) out[2] = std::min(out[2], u0 * aspect - kClear);
}

// Move's pills (picture heights x0, y0, x1, y1; [0] the previous move's on the left, [1] the next one's on the right; main thread):
// kMmPillW x kMmPillH at the ends of swipe zone z, kept kMmPillGap inside the picture (the zone runs past its right edge at 16:9, and
// on a narrow picture the HUD sits near it) and from the other controls' circles (Action reaches into the zone on 20:9, desk
// run), and narrowed to leave the game's centre button (the use part; kMmCentreHalf each side when its rectangle is not known)
// clear; ok false for a side left narrower than kMmPillMin (no pill there, the swipe still changes the move). move: the game's centre
// button (canvas px), null when not known.
void pills(const Circle cs[size_t(Id::kCount)], const float z[4], float aspect, const float* move, float out[2][4], bool ok[2]) {
    const Circle& m = cs[size_t(Id::Move)];
    const float k = 1.f / mm_per_height(), ph = kMmPillH * k * 0.5f, inside = kMmPillGap / mm_per_height();
    float centre = kMmCentreHalf * k;   // half the centre button's width (picture heights)
    if (move) {
        float u0, v0, u1, v1;
        menu_picture::from_canvas(move[0], move[1], aspect, &u0, &v0);
        menu_picture::from_canvas(move[2], move[3], aspect, &u1, &v1);
        centre = 0.5f * (u1 - u0) * aspect;
    }
    for (int s = 0; s < 2; ++s) {
        float edge = s ? std::min(z[2], aspect - inside) : std::max(z[0], inside);
        for (size_t i = 0; i < size_t(Id::Move); ++i) {   // a circle beside the pill's band moves its outer end in
            const Circle& c = cs[i];
            const float dy = std::max(0.f, std::fabs(c.y - m.y) - ph);
            if (c.r <= 0.f || dy >= c.r || (s ? c.x <= m.x : c.x >= m.x)) continue;
            const float half = std::sqrt(c.r * c.r - dy * dy) + kMmPillGap * k;
            edge = s ? std::min(edge, c.x - half) : std::max(edge, c.x + half);
        }
        const float wd = std::min(kMmPillW * k, std::fabs(edge - m.x) - centre);
        ok[s] = wd >= kMmPillMin * k;
        out[s][0] = s ? edge - wd : edge, out[s][2] = s ? edge : edge + wd;
        out[s][1] = m.y - ph, out[s][3] = m.y + ph;
    }
}
// Move's part under x, y (picture heights; main thread): -1 the previous pill, 1 the next one, 0 else (the use part). A pill takes the
// drawn pill grown by kMmPillSlack up, down and outward (a thumb's margin; inward the use part starts at its edge), never the zone's
// whole column (a tap above a narrowed pill changed the move).
int move_part(float x, float y, float aspect) {
    float pr[2][4];
    bool ok[2], cached = false;
    {   // the pills frame() laid out for the drawn shape (a held pill asks every frame); laid out here only for another shape
        std::lock_guard<std::mutex> lock(g.m);
        const float ph = g.pic_h.load(std::memory_order_relaxed);
        if ((cached = ph > 0.f && std::fabs(g.pic_w.load(std::memory_order_relaxed) / ph - aspect) < 1e-3f))
            std::copy(&g.pills[0][0], &g.pills[0][0] + 8, &pr[0][0]), ok[0] = g.pill_ok[0], ok[1] = g.pill_ok[1];
    }
    if (!cached) {
        Circle cs[size_t(Id::kCount)];
        float mv[4], z[4], pouch[4];
        const bool have = layout_now(aspect, mm_per_height(), cs, mv);
        swipe_zone(cs[size_t(Id::Move)], aspect, touch_map::world_rect(touch_map::WorldPart::Pouch, pouch) ? pouch : nullptr, z);
        pills(cs, z, aspect, have ? mv : nullptr, pr, ok);
    }
    const float m = kMmPillSlack / mm_per_height();
    for (int s = 0; s < 2; ++s)
        if (ok[s] && y >= pr[s][1] - m && y <= pr[s][3] + m && (s ? x >= pr[1][0] && x <= pr[1][2] + m : x >= pr[0][0] - m && x <= pr[0][2]))
            return s ? 1 : -1;
    return 0;
}

}  // namespace

void settings(const play::Settings& s) { touch_layout::counter_top_right(s.fps.show && s.fps.corner == play::Corner::TopRight); }

play::Act effective(uint16_t action) {
    const bool m2 = touch_mode::visuals();   // outside mode 2: the defaults (mode 1's fixed buttons), no lookup runs there
    for (size_t i = 0; i < kLookedCount; ++i)
        if (kLooked[i].action == action) {
            const uint8_t a = m2 ? g.eff[i].load(std::memory_order_relaxed) : 0;   // 0 (None): no lookup yet
            return a ? static_cast<play::Act>(a) : kLooked[i].def;
        }
    return play::Act::None;
}

namespace {
// Menu's finger (mode 2's own controls only): lifted before kMenuHoldNs it is a tap (Plus, held kMinPressNs from the lift: the menu);
// held kMenuHoldNs it presses the right stick click once (beside a home the game shows the habitat area) and the rest of
// that finger presses nothing. Meanwhile an arc fills round Menu in the accent, the hold language of the Drop ring; fired,
// it stays a full ring until the lift. True: the generic part below presses Menu's own button (the tap).
bool menu_is_press(State::Press& p, const play::Finger& f, uint64_t now) {
    if (g.menu_fired && f.id == g.menu_finger) {
        if (!f.down) {
            g.menu_fired = false;
            g.menu_hold.store(0, std::memory_order_relaxed);
        }
        return false;
    }
    const uint64_t t = (f.down ? now : f.up_ns) - f.down_ns;
    if (f.down && t < kMenuHoldNs) {
        g.menu_hold.store(f.down_ns, std::memory_order_relaxed);
        return false;
    }
    if (!f.down) {
        g.menu_hold.store(0, std::memory_order_relaxed);
        return true;
    }
    g.menu_fired = true;
    g.menu_finger = f.id;
    g.menu_hold.store(1, std::memory_order_relaxed);   // landed long ago for the draw: the full ring
    p.down = p.lifted = true;
    p.act = play::Act::BtnRStick;
    p.until = now + kMinPressNs;
    NXLOG_I("touch", "own: menu held %.0f ms -> %s (long press)", static_cast<double>(t) / 1e6, play::act_info(p.act).name);
    feedback::tap(2, "menu long press");
    touch_pinch::observe_click(now);   // indoors the click is a camera distance step: the pinch's remembered one follows it
    return false;
}

// Move's finger: moved >= 3 mm sideways (twice as far as up or down) within 150 ms = a swipe, which at the lift starts the move change when
// the sideways travel is >= 4 mm (else nothing); moved >= 3 mm any other way within 150 ms = a flick, nothing (a vertical or diagonal
// flick is no press); else a press of the use-move button (a tap lifted within 150 ms, or held while still down), or on a pill (p.part)
// that pill held, which changes the move once at the lift. True: it is a press of the use-move button, the generic part below holds it.
bool move_is_press(State::Press& p, const play::Finger& f, uint64_t now) {
    using M = State::Move;
    if (p.move == M::Idle) {
        p.move = M::Pending;
        p.part = static_cast<int8_t>(move_part(f.down_u * f.aspect, f.down_v, f.aspect));
    }
    const float k = mm_per_height(), dx = (f.u - f.down_u) * f.aspect * k, dy = (f.v - f.down_v) * k;
    const uint64_t t = (f.down ? now : f.up_ns) - f.down_ns;
    if (p.move == M::Pending && t < kSwipeWindowNs && std::fabs(dx) >= kSwipeStartMm && std::fabs(dx) >= 2.f * std::fabs(dy)) p.move = M::Swipe;
    if (p.move == M::Pending && t < kSwipeWindowNs && std::hypot(dx, dy) >= kSwipeStartMm) p.move = M::Flick;
    if (p.move == M::Pending && (!f.down || t >= kSwipeWindowNs)) p.move = M::Press;
    if (p.move == M::Flick && !f.down) {
        NXLOG_I("touch", "own: move -> flick (no swipe): nothing");
        p = {};
    }
    if (p.move == M::Swipe && !f.down) {
        if (std::fabs(dx) >= kSwipeFireMm) {
            NXLOG_I("touch", "own: move -> swipe %s", dx < 0 ? "left" : "right");
            touch_move_change::start(dx < 0 ? -1 : 1, now);
        }
        p = {};
    }
    if (p.move == M::Press && p.part) {   // a held pill: the finger slid off it lets go of it (no change at the lift; back on: held again)
        const bool on = move_part(f.u * f.aspect, f.v, f.aspect) == p.part;
        g.pill_down.store(f.down && on ? p.part : 0, std::memory_order_relaxed);
        if (!f.down) {
            if (on) {
                NXLOG_I("touch", "own: move -> %s pill tapped", p.part < 0 ? "previous" : "next");
                feedback::tap(1, p.part < 0 ? "move previous" : "move next");
                touch_move_change::start(p.part, now);
            } else {
                NXLOG_I("touch", "own: move -> %s pill: lifted off it, nothing", p.part < 0 ? "previous" : "next");
            }
            p = {};
        }
        return false;
    }
    return p.move == M::Press;
}
}  // namespace

void press(Id id, const play::Finger& f, uint64_t now, bool fresh) {
    State::Press& p = g.press[size_t(id)];
    const char* name = touch_layout::name(id);
    if (fresh && f.down) ++p.fingers;
    else if (!fresh && !f.down && p.fingers) --p.fingers;   // lifted or canceled: it was counted when it landed
    if (id == Id::Sprint) {   // a switch: a tap (the lift, on the button) flips it, nothing is held
        if (!f.down && !f.canceled && f.up_ns - f.down_ns <= kSprintTapNs) {
            const bool on = !g.sprint.load(std::memory_order_relaxed);
            g.sprint.store(on, std::memory_order_relaxed);
            NXLOG_I("touch", "own: sprint %s", on ? "on" : "off");
            feedback::tap(1, "sprint");
        }
        return;
    }
    if (f.canceled) {   // released for it: no minimum, nothing pressed after (another finger still on it keeps it)
        if (p.fingers) return;
        if (p.down) release(id, name);
        else p = {};
        if (id == Id::Move) g.pill_down.store(0, std::memory_order_relaxed);
        if (id == Id::Menu) g.menu_fired = false, g.menu_hold.store(0, std::memory_order_relaxed);
        return;
    }
    if (id == Id::Move && !move_is_press(p, f, now)) return;
    if (id == Id::Menu && !menu_is_press(p, f, now)) return;
    if (!p.down) {   // a finger that landed and lifted between two frames is first seen lifted: still a press
        p.down = true;
        p.act = button_of(id);
        // the frame that sees it holds it; Menu is pressed only at the lift (a tap), so its minimum runs from then
        p.until = std::max((id == Id::Menu ? now : f.down_ns) + kMinPressNs, now + 1);
        NXLOG_I("touch", "own: %s -> %s down", name, play::act_info(p.act).name);
        feedback::tap(1, name);   // the click of every press (Menu's long press is its own, firmer one)
    }
    p.lifted = p.fingers == 0;
}

uint64_t held(uint64_t now) {
    uint64_t bits = 0;
    uint32_t lit_mask = 0;
    for (size_t i = 0; i < size_t(Id::kCount); ++i) {
        State::Press& p = g.press[i];
        if (!p.down) continue;
        if (p.lifted && now >= p.until) release(static_cast<Id>(i), touch_layout::name(static_cast<Id>(i)));
        else bits |= 1ull << static_cast<int>(p.act), lit_mask |= 1u << i;
    }
    g.pressed.store(lit_mask, std::memory_order_relaxed);
    return bits | touch_move_change::step(now);
}

void release_all(const char* why) {
    // the move change opens the wheel screen itself: that screen opening (and closing) lets nothing of it go
    if (std::strncmp(why, "a screen", 8) != 0 && std::strcmp(why, "the screen closed") != 0) touch_move_change::stop(why);
    bool any = false;
    for (State::Press& p : g.press) any |= p.down;
    g.press[size_t(Id::Move)] = {};   // also an undecided or swiping finger (its lift is then no swipe)
    g.pill_down.store(0, std::memory_order_relaxed);
    g.press[size_t(Id::Menu)] = {};   // also an undecided Menu finger (its lift is then no tap)
    g.menu_hold.store(0, std::memory_order_relaxed);
    g.menu_fired = false;
    g.pressed.store(0, std::memory_order_relaxed);
    if (!any) return;
    for (size_t i = 0; i < size_t(Id::kCount); ++i)
        if (g.press[i].down) g.press[i] = {};
    NXLOG_I("touch", "own: release all (%s)", why);
}

bool changing_move() { return touch_move_change::running(); }

bool sprint_enabled() { return g.sprint.load(std::memory_order_relaxed); }

void tick(::Ctx* c, uint64_t base, bool world) {
    if (!touch_mode::visuals()) {   // nothing to look up or show outside mode 2; its first tick looks up at once
        g.ticks = 0;
        return;
    }
    if (g.ticks++ % kLookupTicks == 0) {   // the game's own lookup, so a swapped Run / Jump setting is followed
        const uint64_t mgr = guest::deref(base + layout::kInputMgr);
        for (size_t i = 0; i < kLookedCount; ++i) {
            play::Act a = kLooked[i].def;
            if (mgr) {
                const int code = static_cast<int>(guest::call(c, base + layout::kActionButton, mgr, kLooked[i].action, 1, 0) & 0xff);
                if (const play::Act got = touch_map::act_of_button(code); got != play::Act::None) a = got;   // a d-pad code keeps the default
            }
            g.eff[i].store(static_cast<uint8_t>(a), std::memory_order_relaxed);
        }
    }
    touch_visibility::tick(world);
}

namespace {
// The app's menu (house) button follows the controls (0x8103, value kAppOff / kAppHidden / kAppShown): drawn as before while mode 2 is
// off, at 7 mm in the open world (and on the title) while the controls show, hidden with them (a screen, a menu, a load, a fade).
// Hidden is sent again every kAppBeatNs: the app shows the button after 3 s with none (a frozen game left the player no
// way out of it), so a stalled main loop cannot keep it hidden.
constexpr uint32_t kAppOwnControls = 3;   // GameHost::app_message what: 0x8103
enum : int32_t { kAppOff = 0, kAppHidden = 1, kAppShown = 2 };
constexpr uint64_t kAppBeatNs = 1'000'000'000;
void tell_app(play::GameHost* host, int32_t v, uint64_t now) {
    if (!host) return;
    if (host != g.app_host) g.app_host = host, g.app_sent = -1;
    if (v == g.app_sent) {
        if (v != kAppHidden || now - g.app_ns < kAppBeatNs) return;
        ++g.app_beats;   // the heartbeat: not logged one by one (counted in the next change's line)
    } else {
        NXLOG_I("touch", "touch controls: app menu button %s (0x8103 %d; %u hidden heartbeats before)",
                v == kAppOff ? "as before (mode 2 off)" : v == kAppShown ? "shown" : "hidden", v, g.app_beats);
        g.app_sent = v, g.app_beats = 0;
    }
    g.app_ns = now;
    host->app_message(kAppOwnControls, v);
}
}  // namespace

void frame(play::GameHost* host, uint64_t now, bool title) {
    if (!touch_mode::visuals()) {   // nothing drawn, nothing hit (mode 1, Full with a pad): no picture scans, the rule starts over
        touch_visibility::reset();
        tell_app(host, kAppOff, now);
        return;
    }
    float r[4], c[4], p[4];
    const bool have = touch_map::world_rect(touch_map::WorldPart::MoveHud, r);
    const bool bubble = touch_map::world_rect(touch_map::WorldPart::Bubble, c);
    const bool pouch = touch_map::world_rect(touch_map::WorldPart::Pouch, p);
    const bool a_prompt = touch_map::a_prompt_fresh(), active = bubble || a_prompt;
    if (active != g.active.load(std::memory_order_relaxed)) {
        g.active.store(active, std::memory_order_relaxed);
        if (active) g.active_ns = now;
        NXLOG_I("touch", "touch controls: action %s (cross %d, A prompt or in-hand prompt %d)", active ? "active" : "idle", bubble, a_prompt);
    }
    g.pulse.store(active && now - g.active_ns < kPulseNs ? 1.f - static_cast<float>(now - g.active_ns) / static_cast<float>(kPulseNs) : 0.f,
                  std::memory_order_relaxed);
    g.names.store(settings::get_bool(settings::Key::TouchButtonNames), std::memory_order_relaxed);
    touch_visibility::frame(now, have, pouch, bubble);
    tell_app(host, touch_visibility::on() || title ? kAppShown : kAppHidden, now);
    if (pouch) touch_move_change::pouch_seen(now);
    // Move's pills at the last draw's shape, for the next draw: computed again only when what they are made of moved (the shape, the
    // mm, the places, the move HUD's and the pouch's rectangles)
    const float ph = g.pic_h.load(std::memory_order_relaxed), aspect = ph > 0.f ? g.pic_w.load(std::memory_order_relaxed) / ph : 0.f;
    float key[kPillKey] = {aspect, mm_per_height(), static_cast<float>(touch_layout::generation() & 0xffffu), have ? 1.f : 0.f,
                           pouch ? 1.f : 0.f};
    if (have) std::copy(r, r + 4, key + 5);
    if (pouch) std::copy(p, p + 4, key + 9);
    std::lock_guard<std::mutex> lock(g.m);
    g.have_move = have;
    if (have) std::copy(r, r + 4, g.move);
    if (ph <= 0.f || std::equal(key, key + kPillKey, g.pill_key)) return;
    std::copy(key, key + kPillKey, g.pill_key);
    Circle cs[size_t(Id::kCount)];
    touch_layout::place_all(aspect, mm_per_height(), have ? g.move : nullptr, cs);
    float z[4];
    swipe_zone(cs[size_t(Id::Move)], aspect, pouch ? p : nullptr, z);
    pills(cs, z, aspect, have ? g.move : nullptr, g.pills, g.pill_ok);
}

bool visible() { return touch_mode::visuals() && touch_visibility::on(); }

bool move_hud(float out[4]) {
    std::lock_guard<std::mutex> lock(g.m);
    if (g.have_move) std::copy(g.move, g.move + 4, out);
    return g.have_move;
}

float mm_per_height() { return g.mm_h.load(std::memory_order_relaxed); }

void set_picture_mm(float mm) {
    if (mm > 0.f) g.mm_h.store(mm, std::memory_order_relaxed);
}

int hit(float u, float v, float aspect) {
    if (!overlay_active() || aspect <= 0.f) return -1;   // drawn: also while fading out (a finger on a drawn control is that control's)
    Circle cs[size_t(Id::kCount)];
    layout_now(aspect, mm_per_height(), cs);
    const float x = u * aspect;
    for (size_t i = 0; i < size_t(Id::Move); ++i)
        if (cs[i].r > 0.f && std::hypot(x - cs[i].x, v - cs[i].y) <= cs[i].r) return static_cast<int>(i);
    float hud[4];
    // Move: the swipe zone (kMmSwipeW wide, which holds the circle, clear of the pouch), only while the game draws the move HUD
    float z[4], pouch[4];
    swipe_zone(cs[size_t(Id::Move)], aspect, touch_map::world_rect(touch_map::WorldPart::Pouch, pouch) ? pouch : nullptr, z);
    if (move_hud(hud) && x >= z[0] && x <= z[2] && v >= z[1] && v <= z[3]) return static_cast<int>(Id::Move);
    return -1;
}

namespace {
// A leaf from x, y (its foot) along the unit vector ux, uy: rounder near the foot, pointed at the tip.
void leaf(gfx::OverlayCanvas& c, float x, float y, float ux, float uy, float length, float half, uint32_t rgba) {
    constexpr int kSteps = 10;
    float pt[2 * kSteps][2];
    for (int i = 0; i < 2 * kSteps; ++i) {   // out along one edge, back along the other: clockwise on screen
        const float t = static_cast<float>(i <= kSteps ? i : 2 * kSteps - i) / kSteps;
        const float side = (i <= kSteps ? -half : half) * std::sin(3.14159265f * std::pow(t, 0.8f));
        pt[i][0] = x + ux * t * length - uy * side;
        pt[i][1] = y + uy * t * length + ux * side;
    }
    c.convex(pt, 2 * kSteps, rgba);
}

// The floating stick, only with a thumb on it: a soft ring where the thumb landed (it never moves), the knob on the thumb (it stops inside the
// ring) and, once the push counts, a leaf outside the ring that points its way.
void draw_stick(gfx::OverlayCanvas& c, const float st[4], float fade, float line_scale) {
    const float w = c.width(), h = c.height(), px = c.px_per_mm(), cx = st[0] * w, cy = st[1] * h;
    const float ring = kMmStickBase * 0.5f * px, knob = kMmStickKnob * 0.5f * px * kDrawScale, stroke = 0.9f * px;
    c.fill(cx - ring, cy - ring, cx + ring, cy + ring, alpha_of(kFill, 0.16f * fade), ring);
    const float in = ring - 0.5f * stroke, edge = ring - stroke;   // the ink line inside the ring keeps it visible on snow or sand, as Action's
    c.rect(cx - in, cy - in, cx + in, cy + in, alpha_of(kFill, 0.75f * fade), stroke / line_scale, in);
    c.rect(cx - edge, cy - edge, cx + edge, cy + edge, alpha_of(kIcon, 0.35f * fade), 0.25f * px / line_scale, edge);
    const float fx = st[2] * w - cx, fy = st[3] * h - cy, far = std::hypot(fx, fy), travel = touch_move::kStickRadiusMm * px, reach = std::min(far, travel);
    const float ux = far > 0.f ? fx / far : 0.f, uy = far > 0.f ? fy / far : 0.f;
    disc(c, cx + ux * reach, cy + uy * reach, knob, fade, line_scale);
    if (reach <= touch_move::kStickDead * travel) return;
    const bool run = reach >= touch_move::kRunAt * travel && g.sprint.load(std::memory_order_relaxed);
    const float foot = ring + kLeafGapMm * px, line = kLeafEdgeMm * px, x = cx + ux * foot, y = cy + uy * foot, length = kLeafMm * px;
    leaf(c, x - ux * line, y - uy * line, ux, uy, length + 2.5f * line, kLeafHalfMm * px + line, alpha_of(kLeafInk, fade));
    leaf(c, x, y, ux, uy, length, kLeafHalfMm * px, alpha_of(run ? kAccent : kLeaf, fade));
    c.line(x, y, x + ux * 0.75f * length, y + uy * 0.75f * length, alpha_of(run ? kFill : kLeafInk, 0.7f * fade), 0.3f * px / line_scale);   // the midrib
}
}  // namespace

bool overlay_active() { return touch_mode::visuals() && (touch_visibility::alpha() > 0.f || touch_edit::active()); }

void overlay_draw(gfx::OverlayCanvas& c) {
    const bool edit = touch_edit::active();
    const float h = c.height(), w = c.width(), fade = edit ? 1.f : touch_visibility::alpha();
    if (!overlay_active() || h <= 0.f || w <= 0.f) return;
    g.pic_w.store(w, std::memory_order_relaxed);
    g.pic_h.store(h, std::memory_order_relaxed);
    g.px_mm.store(c.px_per_mm(), std::memory_order_relaxed);
    g.mm_h.store(h / c.px_per_mm(), std::memory_order_relaxed);
    Circle cs[size_t(Id::kCount)];
    layout_now(w / h, h / c.px_per_mm(), cs);
    const float line_scale = std::max(1.f, h / 1080.f);   // the canvas multiplies a stroke's thickness by this
    const uint32_t pressed = g.pressed.load(std::memory_order_relaxed);
    const bool names = g.names.load(std::memory_order_relaxed) || edit;   // the editor names every button
    const bool sprint_on = g.sprint.load(std::memory_order_relaxed);
    for (size_t i = 0; i < size_t(Id::Move); ++i) {
        const float x = cs[i].x * h, y = cs[i].y * h, r = cs[i].r * h * kDrawScale, k = fade;
        const bool down = (pressed >> i) & 1u;   // Menu: its tap (and the long press); the hold arc shows the undecided finger
        if (static_cast<Id>(i) == Id::Action) {
            action(c, x, y, r, k, line_scale, down);
        } else if (static_cast<Id>(i) == Id::Sprint) {   // a switch: the running figure on the lit disc while on, the walking figure on a plain one when off
            if (sprint_on) {
                lit(c, Icon::Run, x, y, r, k, line_scale);
            } else {
                disc(c, x, y, r, k, line_scale);
                touch_icons::draw(c, Icon::Walk, x, y, kIconSide * r * 0.5f, alpha_of(kIcon, k));
            }
        } else if (down) {
            lit(c, kIcons[i], x, y, r * (1.f + kPressGrow), k, line_scale);
        } else {
            disc(c, x, y, r, k, line_scale);
            touch_icons::draw(c, kIcons[i], x, y, kIconSide * r * 0.5f, alpha_of(kIcon, k));
        }
        const char* label = static_cast<Id>(i) == Id::Sprint ? (sprint_on ? "Run" : "Walk") : kLabels[i];   // Sprint: the word follows its icon
        if (names) {   // a small name under the disc, on a dark pill so it reads on any ground; it fits the gap to the control below
            const float px = c.px_per_mm(), size = kNameMm * px, tw = c.text_width(label, size), pad = 0.35f * size;
            const float tx = std::clamp(x - 0.5f * tw, pad, std::max(pad, w - tw - pad)), ty = std::min(y + r + kNameGapMm * px, h - size);
            c.fill(tx - pad, ty, tx + tw + pad, ty + size, alpha_of(kNameBack, k), 0.5f * size);
            c.text(tx, ty, alpha_of(kNameInk, k), label, size);
        }
    }
    // Menu's hold arc (menu_is_press): clockwise from the top over kMenuHoldNs, a full ring once fired, inside the rim
    if (const uint64_t t0 = g.menu_hold.load(std::memory_order_relaxed); t0 && cs[size_t(Id::Menu)].r > 0.f) {
        const uint64_t now = FrameLimiter::now_ns();
        const float t = std::clamp(static_cast<float>(now > t0 ? now - t0 : 0) / kMenuHoldNs, 0.f, 1.f);
        const float r = cs[size_t(Id::Menu)].r * h * kDrawScale, sw = kHoldWidth * 2.f * r;
        constexpr float kPi = 3.14159265f;
        if (t > 0.f)
            c.arc(cs[size_t(Id::Menu)].x * h, cs[size_t(Id::Menu)].y * h, r - 0.5f * sw, -0.5f * kPi, -0.5f * kPi + 2.f * kPi * t,
                  alpha_of((pressed >> size_t(Id::Menu)) & 1u ? kFill : kAccent, fade), sw / line_scale);   // light on the lit Menu
    }
    if (edit) return touch_edit::draw(c, cs);
    bool have_move;
    {
        std::lock_guard<std::mutex> lock(g.m);
        have_move = g.have_move;
    }
    float pr[2][4];
    bool ok[2];
    {
        std::lock_guard<std::mutex> lock(g.m);
        std::copy(&g.pills[0][0], &g.pills[0][0] + 8, &pr[0][0]);
        ok[0] = g.pill_ok[0], ok[1] = g.pill_ok[1];
    }
    // Move: a thin chevron per side pointing out, in the icon colour (the accent while held), no pill drawn: the move itself reads as
    // the tap target; the pill's rectangle stays its hit area
    for (int s = 0; have_move && s < 2; ++s) {
        if (!ok[s]) continue;
        const float x0 = pr[s][0] * h, y0 = pr[s][1] * h, x1 = pr[s][2] * h, y1 = pr[s][3] * h;
        const bool held = g.pill_down.load(std::memory_order_relaxed) == (s ? 1 : -1);
        const float hw = 0.5f * kChevronW * (x1 - x0), hh = 0.5f * kChevronH * (y1 - y0), cx = 0.5f * (x0 + x1), cy = 0.5f * (y0 + y1);
        const float dir = s ? 1.f : -1.f, th = kChevronStroke * (x1 - x0) / line_scale;
        const uint32_t col = alpha_of(held ? kAccent : kIcon, fade);
        c.line(cx - dir * hw, cy - hh, cx + dir * hw, cy, col, th);
        c.line(cx + dir * hw, cy, cx - dir * hw, cy + hh, col, th);
    }
    float st[4];
    bool stick;
    {
        std::lock_guard<std::mutex> lock(g.m);
        stick = g.stick;
        std::copy(g.stick_uv, g.stick_uv + 4, st);
    }
    if (stick) draw_stick(c, st, fade, line_scale);
}

void set_stick(bool on, float u0, float v0, float u, float v) {
    bool engaged;
    {
        std::lock_guard<std::mutex> lock(g.m);
        engaged = on && !g.stick;
        g.stick = on;
        g.stick_uv[0] = u0, g.stick_uv[1] = v0, g.stick_uv[2] = u, g.stick_uv[3] = v;
    }
    if (engaged) feedback::tap(1, "stick");   // one light tick when the stick starts, none while it is dragged
}

size_t canvas_rects(float (*out)[4], size_t max) {
    const float w = g.pic_w.load(std::memory_order_relaxed), h = g.pic_h.load(std::memory_order_relaxed);
    if (!(h > 0.f) || !visible()) return 0;
    const float aspect = w / h;
    Circle cs[size_t(Id::kCount)];
    layout_now(aspect, mm_per_height(), cs);
    size_t n = 0;
    for (size_t i = 0; i < size_t(Id::kCount) && n < max; ++i) {
        if (!(cs[i].r > 0.f)) continue;
        menu_picture::to_canvas((cs[i].x - cs[i].r) / aspect, cs[i].y - cs[i].r, aspect, &out[n][0], &out[n][1]);
        menu_picture::to_canvas((cs[i].x + cs[i].r) / aspect, cs[i].y + cs[i].r, aspect, &out[n][2], &out[n][3]);
        ++n;
    }
    return n;
}

#if NXRT_TESTTOOLS
void where_line(char* out, size_t size) {
    size_t at = 0;
    const auto add = [&](const char* fmt, auto... args) {
        if (at < size) at += static_cast<size_t>(std::max(0, std::snprintf(out + at, size - at, fmt, args...)));
    };
    out[0] = 0;
    const float w = g.pic_w.load(), h = g.pic_h.load();
    if (h > 0.f) {
        const float aspect = w / h;
        Circle cs[size_t(Id::kCount)];
        float mv[4];
        const bool have = layout_now(aspect, mm_per_height(), cs, mv);
        for (size_t i = 0; i < size_t(Id::kCount); ++i) add("%s %.0f %.0f %.0f px\n", touch_layout::name(static_cast<Id>(i)), cs[i].x * h, cs[i].y * h, 2.f * cs[i].r * h);
        float z[4], pouch[4];   // Move's swipe zone (hit)
        swipe_zone(cs[size_t(Id::Move)], aspect, touch_map::world_rect(touch_map::WorldPart::Pouch, pouch) ? pouch : nullptr, z);
        add("rect swipe %.0f %.0f %.0f %.0f\n", z[0] * h, z[1] * h, z[2] * h, z[3] * h);
        float pl[2][4];   // Move's pills as drawn (hit: kMmPillSlack around them)
        bool ok[2];
        pills(cs, z, aspect, have ? mv : nullptr, pl, ok);
        for (int s = 0; s < 2; ++s)
            if (ok[s]) add("rect %s %.0f %.0f %.0f %.0f\n", s ? "next" : "prev", pl[s][0] * h, pl[s][1] * h, pl[s][2] * h, pl[s][3] * h);
        const auto rect = [&](const char* name, const float r[4]) {   // canvas px -> picture px
            float u0, v0, u1, v1;
            menu_picture::from_canvas(r[0], r[1], aspect, &u0, &v0);
            menu_picture::from_canvas(r[2], r[3], aspect, &u1, &v1);
            add("rect %s %.0f %.0f %.0f %.0f\n", name, u0 * w, v0 * h, u1 * w, v1 * h);
        };
        float r[4];
        if (touch_map::world_rect(touch_map::WorldPart::Pouch, r)) rect("pouch", r);
        if (touch_map::world_rect(touch_map::WorldPart::MoveHud, r)) rect("move", r);
        if (touch_map::world_rect(touch_map::WorldPart::Bubble, r)) rect("bubble", r);
        float pr[32][4];
        const size_t n = touch_map::prompt_rects(pr, 32);
        for (size_t i = 0; i < n; ++i) {
            char name[40];
            std::snprintf(name, sizeof name, "prompt %zu", i);
            rect(name, pr[i]);
        }
    }
    add("action active %d\n", g.active.load() ? 1 : 0);
    add("visible %d px_per_mm %.2f fade %.2f", visible() ? 1 : 0, g.px_mm.load(), touch_visibility::alpha());
}
#endif

}  // namespace nxrt::games::pkp::touch_controls
