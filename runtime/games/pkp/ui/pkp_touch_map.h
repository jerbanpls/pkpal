// SPDX-License-Identifier: GPL-3.0-or-later
// Game layer, native touch: from a point on the picture to what is under it (pkp_touch_map.cpp): a menu entry of a family that direct
// selection (ui/pkp_select.h) knows, a key guide prompt, a page button, a panel, or nothing. The entry's index comes from its pane's
// name and the family's rule (never from the pane scanner's "selected" guess); what the top screen is comes from the screen stack.
#pragma once
#include <cstddef>
#include <cstdint>

#include "ui/pkp_select.h"
#include "play_types.h"

struct Ctx;

namespace nxrt::games::pkp::touch_map {

// Entry: `target` is set. Prompt / PageButton: `act` is the button it stands for. Nothing: inside a panel of the screen, on no entry,
// or no pane picture of the current top screen yet (the first frames after it changed; prompts still resolve then).
// Outside: outside every panel of a mapped screen, or beside the common window's frame on the PC; in mode 2 also
// beside an unmapped screen (kind Other) that draws its own B prompt (pkp_touch_map.cpp unmapped_outside; unmapped else).
// Unmapped: the top screen has no adapter (prompts and the L / R header parts still resolve there); `pane` is the list entry under
// the point (the generic walk's target, ui/pkp_menu_walk.h), 0 when there is none.
// The world (no screen): the HUD pouch's slots are entries, the prompt list and the move wheel's centre (ZR) are prompts. A tab label
// has no hit of its own: no screen's tab panes are proven.
enum class Hit { Nothing, Entry, Prompt, PageButton, Outside, Unmapped };

// target.screen is the top screen's kind for every hit; pane and x0..y1 (canvas pixels, y down) are the entry's, prompt's or page
// button's pane, 0 for the other hits.
struct Where {
    Hit hit = Hit::Nothing;
    select::Target target{};
    play::Act act = play::Act::None;
    uint64_t pane = 0;
    uint64_t layout = 0;   // a key guide prompt's part layout (a client's own prompt takes the tap: key_guide::click), else 0
    float x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    bool dialog = false;   // a text waiting for A (the talk window's advance arrow drawn, no choice box) or the title; the hit is Nothing
    bool grown = false;    // a Prompt / PageButton hit outside its own rectangle (x0..y1): its grown thumb margin or the finger margin
    // A Settings row's value strip: the touched value's distance from the current one (d-pad right steps, left when negative); 0 on the
    // row's label or the current value.
    int value_steps = 0;
    bool on_values = false;   // the point is on a Settings row's values (value_steps 0: on the one it shows), not on its label
    // A Settings slider row's bar: the touched fraction of the bar (0..1, -1 elsewhere) and the row's layout instance (knob_of).
    float slider = -1.f;
    uint64_t row_layout = 0;
    bool knob = false;     // the point is on the slider's knob (within kKnobGrab): a horizontal drag from it moves the slider
    float radius = -1.f;   // the drawn shape's corner radius (canvas px) where the press feedback's default is not it, else -1
    // A page button with a big storage box open: 1 the box's own L / R (its pages), 2 the bag's; 0 no big box. The game pages the panel
    // the cursor is in, so a tap on the other panel's button moves the cursor into that panel first (ui/pkp_menu_touch.cpp).
    int box_page = 0;
    // A key guide prompt's input action (its record's row, layout::kAction*), 0 for any other hit. A prompt for layout::kActionDrop (a
    // destructive one) takes only its own rectangle: no finger margin, no grown thumb margin.
    uint16_t action = 0;
    // The prompt's label asks for its button to be held (layout::kGuideHoldLabels): a finger kept on it holds the button. hold_to_sort: the
    // bag's Hold to Sort, whose button does something else when tapped (X: Swap), so a tap on it never presses it.
    bool hold = false, hold_to_sort = false;
};

// A list a vertical drag scrolls (list_at): the shown child list (select::shown_list, kind, its selector 0 the cursor), its row pitch
// in canvas pixels, columns, visible rows, count; or `pulses` for a page with no cursor (the PC's environment details: d-pad up / down
// moves it a line, kComfortPitch a line). `pulses` is also an unmapped screen's drag (ui/pkp_menu_touch.cpp: kind Other, a row pitch of
// a fixed distance of finger travel): then `cls` and `screen_ptr` name that screen (the scroll stops when another is on top) and
// `no_fling` keeps the stepping to the finger's travel (no inertia).
struct Scroll {
    bool ok = false, pulses = false, no_fling = false;
    screens::Kind screen = screens::Kind::None;
    float pitch = 0;
    int cols = 1, rows = 0, count = 0;
    uint32_t cls = 0;          // pulses on an unmapped screen: its UI class (0: not checked)
    uint64_t screen_ptr = 0;   // pulses on an unmapped screen: its screen object (0: not checked)
};

// The shortest contact taken as a finger's tap where a phantom contact would act (a world tap's A, a tap through a grown margin):
// a touch panel's phantoms run 30 to 60 ms at its edge (the edge band stops those), and a deliberate quick tap is about 50 ms.
constexpr uint64_t kMinTapNs = 30'000'000;
// A tap: lifted within kTapNs of landing and within kTapSlop of where it landed (picture heights), on either side of native touch.
constexpr uint64_t kTapNs = 300'000'000;
constexpr float kTapSlop = 0.022f;

// What the game-frame tick read of player 1's screens and the world HUD, published at the end of each tick for the main thread, which
// never reads the screen stack itself: a screen popped between two reads of one frame made them disagree (a tap's landing and lift saw
// different screens). Every field is from the same tick.
struct Snapshot {
    static constexpr int kSelectors = 8;
    struct Selector { uint64_t ptr = 0; int selected = -1, count = -1; };
    screens::Top top{};          // the top screen (kind None in the world)
    bool player_live = false;    // the local player is loaded (input/pkp_aim.h player_live)
    bool input_off = false;      // the top screen's selector 0 takes no input (it opens or closes, or a page of it is open over it)
    int bag_state = -1;          // the bag's state (layout::kBagState), -1 on any other screen
    int hud_slot = -1;           // the world HUD's selected handy bag slot (select::hud_slot), -1 when none
    Selector sels[kSelectors];   // the top screen's selectors 0 .. n_sels - 1
    Selector list;               // the shown child list's cursor (select::shown_list, its selector 0), ptr 0 when none
    select::List list_kind = select::List::None;
    bool list_input_off = false;   // its no-input flag (it animates: an entry page's tab change)
    int list_first_row = -1, list_cols = 1, list_rows = 0;   // its first row in view (the selector's own), columns, visible rows
    int n_sels = 0;
    bool menu_up() const { return top.kind != screens::Kind::None; }
    int selected(uint64_t sel) const {   // the index of that selector of the top screen, -1 when it is none of them
        for (int k = 0; k < n_sels; ++k)
            if (sel && sels[k].ptr == sel) return sels[k].selected;
        return -1;
    }
};

void install(uint64_t base);                // the touch feature's install (in every touch mode): records which button each prompt is
// Game-frame tick only: reads what the top screen's entry rules need and publishes the Snapshot; player_live as the caller read it.
void tick(::Ctx* c, uint64_t base, bool player_live);
Snapshot snapshot();                        // any thread: the last tick's Snapshot (all fields default before the first)
// Main thread, every frame: keeps the world's prompt list (recalled while the game hides it) and the layouts drawn before each screen
// came on top (its own layouts are the others: unmapped_outside).
void remember();
void set_prompt_list_shown(bool shown);     // game-frame tick (ui/pkp_touch_guide.cpp): the world's prompt list reads shown (state 2)
// The game's button code (layout::kActionButtons: 4 Y, 5 A, 6 X, 7 B, 8 Minus, 9 Plus, 0xa L, 0xb R, 0xc ZL, 0xd ZR, 0xe / 0xf the stick clicks)
// as the play action; None for the d-pad codes 0..3 (order unknown) and anything else.
play::Act act_of_button(int code);
Where at(float u, float v, float aspect);   // main thread (the pane scanner's thread); u, v in 0..1 of the picture, aspect = w / h
const char* hit_name(Hit h);
// Main thread: the scrollable list under the point (u, v as `at`), ok false when none (no current picture, no list there).
Scroll list_at(float u, float v, float aspect);
// Main thread, a Settings slider (Where::row_layout): its knob's place on the bar now (0..1), and the fraction of the bar at canvas x
// (bar_at), from the current picture; -1 when the row is not in it.
float knob_of(uint64_t row_layout);
float bar_at(uint64_t row_layout, float u, float v, float aspect);
// Main thread: a fresh prompt for `a` is in the current picture (a Settings row whose prompt set shows Confirm on A).
bool prompt_drawn(play::Act a);
// Main thread: a fresh prompt of the game's input action `action` on button `a` is in the current picture (the bag's Drop: kActionDrop).
bool action_drawn(uint16_t action, play::Act a);
// Main thread: the glyph circle of a fresh prompt for key guide action `action` in the current picture (canvas pixels: c[0], c[1] its
// button icon's centre, else its drawn shape's left end; c[2] half the shape's height); false when none is drawn.
bool prompt_glyph(uint16_t action, float c[3]);
// Main thread: the glyph circles (as prompt_glyph) of the fresh prompts in the current picture whose key guide row asks for a hold
// (layout::kGuideHoldLabels) or whose action is `also` (the port's own holds: Drop), at most n, in one scan; how many.
size_t hold_glyphs(uint16_t also, float (*c)[3], size_t n);
// Main thread: the glyph circles (as prompt_glyph) of every fresh prompt in the current picture, with its key guide label and its part
// layout, at most n, in one scan; how many.
size_t label_glyphs(float (*c)[3], uint16_t* labels, uint64_t* layouts, size_t n);
#if NXRT_TESTTOOLS
void set_test_no_handy(bool on);   // test probe: the bag reads as having no handy bag row (its ranges -1, as an early save's bag)
void set_test_tables(size_t guides, size_t widgets);   // test probe: the prompt record and widget tables cut to these sizes, emptied
#endif
// Parts of the world's picture mode 2's own controls keep clear of or follow, as canvas pixels (x0, y0, x1, y1) of the kept picture:
// Bubble = the interaction cross's body (layout::kLayBubbleCross), MoveHud = the move wheel's centre button (layout::kLayMoveHud,
// layout::kNameMoveCentre), Pouch = the union of the HUD pouch's slots. False when that part is not in a current picture (the scanner draws only
// what the game draws: a cross not shown is not in it).
enum class WorldPart { Bubble, MoveHud, Pouch };
bool world_rect(WorldPart p, float r[4]);   // main thread
#if NXRT_TESTTOOLS
size_t prompt_rects(float (*out)[4], size_t max);   // main thread, test probe: the key guide prompt frames of the current picture
#endif
// Main thread: the top screen (not the world) shows the L and R header buttons in a current picture (the bag's page buttons, or the
// header parts (layout::kNameHeaderL / R) on any screen that can draw them, mapped or not: not the main menu, a talk
// window or the title, under which a closing screen's header still draws): L and R change its tab or page.
bool shows_lr();
// Main thread: with a big storage box open (one with pages of its own), the panel under the point: 1 the box's (its grid layout), 2 the bag's (bag grid, handy row),
// 0 neither or no box (a swipe pages the panel it started on, ui/pkp_menu_touch.cpp).
int box_panel_at(float u, float v, float aspect);
// Main thread, the world's "no A on a prompt" rule: A belongs to a prompt now. A prompt for A is in the current picture, or the handy
// bag row shows the in-hand prompt (an item in hand: its own A action, use or place, is on the row's item prompt, whose button cannot be read:
// the row sets that prompt outside the key guide hook; a tap on that prompt presses A), or a part recorded as A or as the in-hand prompt belongs to
// a widget no longer tracked (not known to be refilled since), or a prompt fill was dropped (every table slot held a drawn part), or
// there is no current picture (fail safe: unknown is blocked). Only the parts in the kept picture count.
bool a_on_prompt();
// Main thread: what a_on_prompt reads without its fail-safes: a fresh prompt for A or a fresh in-hand prompt (an item in hand: use or place on
// A) is in the current picture. False with no current picture, a dropped fill or only stale parts (unknown reads as nothing to do).
bool a_prompt_fresh();
// The kept pane picture (ui/pkp_menu_picture.h) is current while its age (menu_picture::age_ms) is 0..kPictureMaxMs: one is kept at
// least every 150 ms unless the screen shrank. `at` answers Nothing with no current picture.
constexpr int kPictureMaxMs = 400;

}  // namespace nxrt::games::pkp::touch_map
