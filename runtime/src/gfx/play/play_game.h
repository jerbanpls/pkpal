// SPDX-License-Identifier: GPL-3.0-or-later
// Play mode's half of the game boundary (docs/GAME_BOUNDARY.md, nxrt/game.h Info::play).
//
// Play mode itself is the game-independent PC front end: the window, the SDL event pump, the frame limiter, the binding engine that turns
// keys, mouse buttons and pads into Switch pad input, the menu pointer state, the F1 overlay and its settings file. What only makes sense for
// one game goes through GamePlay: the hooks on that game's functions (raw mouse aim, camera look, lock-on, display options, menu widgets, the
// tone curve), what the game's state says about the context and its parts of the F1 page. A game without a
// GamePlay table still gets a window, pad input, the frame limiter and the overlay; the context is then always the menu.
//
// Order at start (play.cpp start()): install_render (before the frame-boundary hook), the frame-boundary hook at frame_update, install.
// Order at every frame boundary (main thread): settings_changed (when the page applied new settings), events, pads, frame_begin, the engine's
// tick, frame (the context), then the menu pointer (menu_frame).
#pragma once
#include <cstddef>
#include <cstdint>

#include "nxrt/overlay_canvas.h"

#include "menu_mouse.h"
#include "play_display.h"
#include "play_types.h"

namespace nxrt::play {

// A finger on the touch screen, for a game's own touch gestures (GameHost::fingers).
struct Finger {
    uint64_t id = 0;             // unique while the finger is down
    float u = 0, v = 0;          // on the game's picture, 0..1 (v down); past that range beside the picture
    float down_u = 0, down_v = 0;  // where it landed (a finger that moved before the first call reports both: at 20 fps a swipe
                                   // from the screen's edge was first seen 0.016 further in)
    float aspect = 16.f / 9.f;   // the picture's width / height on screen (a distance in u times this is in picture heights)
    float height_mm = 0;         // the picture's height on screen in mm (the overlay canvas's px_per_mm: a phone's window); 0 unknown
    uint64_t down_ns = 0;        // when it landed (the clock of GamePlay::frame's caller, FrameLimiter::now_ns)
    uint64_t up_ns = 0;          // when it lifted (same clock); 0 while down and for a canceled finger
    bool down = true;            // false: it lifted or was canceled since the last call (reported once, at its last place)
    // With down false: it did not lift, it was released for it (a focus loss, the F1 menu or a prompt opened, the system canceled the
    // touch). Never a tap: the finger may still be on the glass, and how long it was down is not known.
    bool canceled = false;
};

// The input devices play mode sees (GameHost::input_devices).
struct InputDevices {
    uint32_t epoch = 0;   // moves at every pad added or removed and once when `touch` turns true: a change since the last look
    uint8_t pads = 0;     // the open pads this window plays (virtual or physical, as the pad polling reads them)
    bool touch = false;   // a touch screen is known: the platform lists one, or a finger landed (latched)
};

// What play mode offers the game module. Main thread (the thread the game's frame update and input hooks run on) unless noted.
class GameHost {
public:
    virtual ~GameHost() = default;
    virtual const Settings& settings() const = 0;                 // the settings in force
    virtual bool action_active(Act a, uint64_t now_ns) const = 0;  // a binding of the action is held
    // The right stick as the game gets it (dead zone, invert and sensitivity applied), -1..1, + = right and up.
    // Activation edges of the action since start (a binding of it became active: a press, a tap, a wheel notch). A game-side toggle counts these.
    virtual uint64_t action_activations(Act a) const = 0;
    virtual void right_stick(float* x, float* y) const = 0;
    // [pad] look_sens above 1 with the stick far enough out: how many times faster than a full stick the camera is to turn (1 = the stick says
    // it all, right_stick). The game's own turn stops at full deflection, so the game module makes up the rest.
    virtual float look_over() const { return 1.f; }
    // A pad is looking up or down right now (the right stick's vertical axis off centre, or the gyro turning about the pad's pitch axis).
    virtual bool pad_look(bool gyro_enabled) const = 0;
    virtual bool has_input() const = 0;               // play mode's input source is up (pad_look and the game's own look checks apply only then)
    // The game's per-tick player-input function was entered (the game is in play: the context detection and Stats count it). Returns the mouse
    // counts gathered since the last frame boundary on the first call after it (pumping the window's events once more first), zero after that.
    virtual void input_tick(double* dx, double* dy) = 0;
    virtual void aim_applied(double dx, double dy) = 0;           // Stats: the aim used these counts
    virtual bool log_status() const = 0;                          // [play] log_status
    virtual void request_quit_prompt() = 0;                       // opens the "Close the game?" prompt (overlay.h open_quit_prompt)
    // Rebinding from a game's own menu, the same capture as the settings page (play_ui.h UiHost): after begin_capture() the next key press,
    // mouse button or wheel notch does not reach the game; capture_result() returns it once. Escape cancels (capturing() turns false).
    virtual void begin_capture() {}
    virtual bool capturing() const { return false; }
    virtual bool capture_result(InputId*) { return false; }
    virtual void cancel_capture() {}
    virtual bool reserved_key(const InputId&) const { return false; }   // the settings page's own key (F1): never a binding
    // Touch gestures of the game's own. fingers: every finger down now, and once each finger lifted since the last call; returns how many
    // (none while the F1 menu or a prompt holds the input; fingers are collected only from the first call on). touch_output: what the
    // gestures press until the next call, like a pad held by the fingers: the sticks (-1..1, + = right and up) and one bit per held
    // action (1 << Act). pulse: one short press of an action.
    virtual size_t fingers(Finger*, size_t) { return 0; }
    virtual void touch_output(float, float, float, float, uint64_t) {}
    virtual void pulse(Act) {}
    // A short vibration of the device (touch feedback): 1 light, 2 firmer. Does nothing where there is no vibrator; never blocks.
    virtual void haptic(int) {}
    virtual InputDevices input_devices() const { return {}; }
    // A message to the app that hosts the runtime (any thread; does not wait). Android: command 0x8100 + what with the value, to the
    // activity's UI thread; elsewhere only the log line.
    virtual void app_message(uint32_t, int32_t) {}
    // The app's oldest message to the runtime (Android: command 0x8100 + what, logged; others are dropped with a warning); false with
    // none, and always elsewhere. One JNI round trip per call: poll it now and then, not every frame.
    virtual bool app_inbox(uint32_t*, int32_t*) { return false; }
};

// The game's answer at one frame boundary.
struct GameFrame {
    float look_scale = 1.f;          // the gyro's pitch rate is multiplied by this before the game reads it
    Ctx play_ctx = Ctx::Play;        // the context while the game is in play
    bool world = false;              // the player's character is loaded and no screen is open: also where the game's camera does not turn
                                     // (indoors), which play mode does not count as in play
};

struct MenuInput {
    Act press = Act::None;           // one menu action to pulse
    float stick_x = 0, stick_y = 0;  // additional left-stick input while a menu is up
};

struct GameStatus {
    const char* aim = "";            // why the mouse aim does or does not apply now (settings page)
    double pitch_rad = 0;            // the view pitch the aim holds
};

// The display options only a game's own hooks can honour (the F1 settings page lists them only when the game says it has them). Dynamic
// resolution, the render size, anisotropy and LOD bias work for every game and are always listed.
enum : unsigned {
    kDisplayOptFov = 1u << 0,        // [display] fov_offset
    kDisplayOptAspect = 1u << 1,     // [display] aspect
    kDisplayOptBloom = 1u << 2,      // [display] bloom
    kDisplayOptChromatic = 1u << 3,  // [display] chromatic_aberration
    kDisplayOptAll = kDisplayOptFov | kDisplayOptAspect | kDisplayOptBloom | kDisplayOptChromatic,
    kDisplayOptQuality = 1u << 4,    // [display] quality_preset (the game's quality hooks; GamePlay::quality_preset)
};

struct GamePlay {
    unsigned display_options = 0;    // kDisplayOpt* bits: which of the options above the game's display hooks apply (0: none)
    uint64_t frame_update = 0;       // entry hook site (offset in main): once per rendered frame, on the main thread; 0 = play mode is never pumped
    // Before the frame-boundary hook is added: hooks that do not need the host (display options, the tone curve). window_w/h: the client size.
    void (*install_render)(uint64_t base, const DisplaySettings& d, int window_w, int window_h) = nullptr;
    // After it: input, camera, lock-on, menu widgets.
    void (*install)(uint64_t base, GameHost* host, const Settings& s) = nullptr;
    void (*remove)() = nullptr;
    void (*settings_changed)(const Settings& s) = nullptr;       // new settings are in force
    void (*frame_begin)() = nullptr;                             // after the pads are polled
    void (*frame)(bool in_game, double step_seconds, GameFrame* out) = nullptr;
    DisplayLive (*display_live)() = nullptr;                     // what the display hooks use (the menu pointer's geometry)
    uint32_t (*display_hook_calls)() = nullptr;
    // The menu pointer on the game's own menus (menu_mouse.h, the game side): once per frame, its action and optional pointer input.
    void (*menu_frame)(bool menu_up, const mm::Geometry& g, MenuInput* out) = nullptr;
    bool (*menu_over_value)() = nullptr;                          // the pointer is over a slider's track: the wheel steps its value
    bool (*menu_active)() = nullptr;                              // the menu hooks saw an active pointer this frame
    // Once per frame before the context is decided: true while one of the game's menus is up although the game is in play (it keeps calling
    // its input function under an in-game menu). Play mode then treats the frame as a menu: menu context, the pointer, no mouse capture or look.
    bool (*menu_in_game)(bool in_game) = nullptr;
    // The system's back (Android's back gesture or button, which SDL reports as the AC Back key), at its press: the button it stands
    // for now (one press of it, and the key goes no further), or Act::None: the key is an ordinary key, as without a game answer.
    Act (*system_back)() = nullptr;
    void (*status)(GameStatus* out) = nullptr;
    // The game's part of the [play] log_status line, appended after the base fields.
    void (*status_text)(char* buf, size_t n) = nullptr;
    // F1 page, Mouse tab: where = 0 after the sensitivity sliders, 1 after the invert boxes, 2 at the end. Returns true when edit changed.
    bool (*mouse_tab)(int where, Settings& edit) = nullptr;
    // F1 page, Graphics tab (kDisplayOptQuality): writes a quality preset's values into s (the ids of quality_presets(), play_types.h: the display
    // options and the anti-aliasing; a device preset also writes render_scale and fps_cap). False: unknown name.
    bool (*quality_preset)(const char* name, Settings& s) = nullptr;
    // A layer over the game's picture (nxrt/overlay_canvas.h: debug views). The overlay's presenting thread, not the main thread: active() once per
    // presented frame, draw() when it said true. Null: nothing drawn.
    gfx::GameLayer overlay_layer;
};

const GamePlay* game_play();         // the registered game's table, or nullptr

// For settings shown in the game's own menus. Thread safe; the same path as the F1 page (applied at the next frame, written to the file).
Settings current_settings();
void apply_settings(const Settings& s);
uint64_t game_menu_edits();          // how many times apply_settings ran: the F1 page reloads its working copy when this moves

}  // namespace nxrt::play
