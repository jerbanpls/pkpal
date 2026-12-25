// SPDX-License-Identifier: GPL-3.0-or-later
// Play mode: input event routing (handle_event), pad polling and rumble.
#include "play_state.h"

#include <cmath>
#include <utility>
#include <SDL3/SDL_gamepad.h>
#include "../../os/os_android_vibrator.h"
#include "nxrt/perf_report.h"

namespace nxrt::play {
using namespace detail;
namespace detail {

// SDL mouse button (1 left, 2 middle, 3 right, 4 X1, 5 X2) to nn::hid::MouseButton (Left 0, Right 1, Middle 2, Forward 3, Back 4).
uint32_t jc2_button_bit(uint8_t b) {
    switch (b) {
        case 1: return 1u << 0;
        case 3: return 1u << 1;
        case 2: return 1u << 2;
        case 5: return 1u << 3;
        case 4: return 1u << 4;
        default: return 0;
    }
}

void vib_sink(uint32_t slot, int hand, const hid::VibrationValue& v, void*) {
    if (slot != 0 || hand < 0 || hand > 1) return;
    G& st = g();
    st.vib[hand][0].store(v.amp_low);
    st.vib[hand][1].store(v.amp_high);
    st.vib[hand][2].store(v.freq_low);
    st.vib[hand][3].store(v.freq_high);
}

// The pointer is over a slider's track in the game's menu (its menu hooks are active this frame): the wheel steps the value.
bool game_menu_over_value() {
    const GamePlay* gp = game_play();
    return gp && gp->menu_active && gp->menu_over_value && gp->menu_active() && gp->menu_over_value();
}

// The Joy-Con 2 mouse is asked for (mode on, or a request) and on its surface while the game is in play (menus and the map keep their
// bindings and the menu pointer). Its left and right buttons are then the Joy-Con's own buttons (hid_jc2_mouse.cpp jc2_pad_buttons), so
// the bindings must not also send theirs. In auto mode without a request (the mouse merely not captured) clicks stay the bindings'.
bool jc2_owns_clicks() {
    G& st = g();
    return st.engine && ctx_in_play(st.engine->context()) && hid::jc2_mouse_wants_pointer() && hid::jc2_mouse_active();
}

// An input event's own time on now_ns()'s clock. Platform events carry SDL_GetTicksNS() of the moment the event happened (another
// clock): its age is taken now and subtracted from now_ns(). Events with no timestamp (synthetic) get the frame's `now`. Fingers
// drained in one frame used to share the frame time: at 20 fps a tap whose down and up fell in one frame measured 0 ms.
uint64_t event_time(const input::Event& e, uint64_t now) {
    if (!e.timestamp_ns) return now;
    const uint64_t ticks = SDL_GetTicksNS(), at = now_ns();
    const uint64_t age = ticks > e.timestamp_ns ? ticks - e.timestamp_ns : 0;
    return age < at ? at - age : now;
}

// A finger the game does not get because the overlay owns input (its quit prompt, its menu): logged once until a finger gets
// through again, so a touch player's dead screen shows in the log.
void note_finger_dropped(const input::Event& e, const char* why) {
    G& st = g();
    if (e.type != input::EventType::FingerDown || !st.fingers_wanted || st.fingers_dropped) return;
    st.fingers_dropped = true;
    NXLOG_W(kTag, "fingers dropped: %s (logged once until a finger gets through)", why);
}

void release_held(uint64_t now) {
    G& st = g();
    st.engine->release_all(now);
    st.mouse1 = false;
    st.jc2_buttons = 0;
    mm::pointer().on_focus_lost();
}

void handle_event(const input::Event& e, uint64_t now) {
    G& st = g();
    using input::EventType;
    st.events++;
    // the touch screen is known from its first finger, whoever takes it (the overlay, a menu) and before the game asks for fingers;
    // the platform passes only a direct touch screen's fingers (platform.cpp)
    if (e.type == EventType::FingerDown && !st.touch_known) {
        st.touch_known = true;
        st.device_epoch++;
    }
    // rebinding capture comes first: the page asked for the next input
    if (st.capture_state.load() == 1) {
        InputId id;
        bool got = false, cancel = false;
        if (e.type == EventType::KeyDown && !(e.flags & input::kFlagRepeat)) {
            if (e.u.key.scancode == SDL_SCANCODE_ESCAPE) cancel = true;
            else { id = {InKind::Key, e.u.key.scancode}; got = true; }
        } else if (e.type == EventType::MouseButtonDown) {
            id = {InKind::Mouse, e.u.button.button}; got = true;
        } else if (e.type == EventType::MouseWheel && e.u.wheel.dy != 0) {
            id = {InKind::Wheel, e.u.wheel.dy > 0 ? 1 : -1}; got = true;
        }
        if (got) {
            std::lock_guard<std::mutex> lk(st.cap_mu);
            st.cap_id = id;
            st.cap_have = true;
            st.capture_state.store(0);
            return;
        }
        if (cancel) { st.capture_state.store(0); return; }
        // No press reaches the game while capturing, but a release does: a game menu row starts its capture on a key press (the Mouse Mode
        // Key slider moves on the right arrow), and swallowing that key's release left it held in the game, so the slider kept moving and
        // re-armed the capture after every key the player picked.
        if (e.type == EventType::KeyDown) return;
    }
    // The frame rate counter hotkey: flips the counter and never reaches the game (press, repeat and release).
    if (st.overlay && (e.type == EventType::KeyDown || e.type == EventType::KeyUp) && st.settings.fps.key.kind == InKind::Key &&
        e.u.key.scancode == st.settings.fps.key.code) {
        if (e.type == EventType::KeyDown && !(e.flags & input::kFlagRepeat)) toggle_fps_counter();
        return;
    }
    // The quit key: opens the "Close the game?" prompt and never reaches the game (press, repeat and release). Not while the on-screen
    // keyboard is up: a letter key must type there.
    if (st.overlay && (e.type == EventType::KeyDown || e.type == EventType::KeyUp) && st.settings.quit.key.kind == InKind::Key &&
        e.u.key.scancode == st.settings.quit.key.code && !st.overlay->keyboard_open()) {
        if (e.type == EventType::KeyDown && !(e.flags & input::kFlagRepeat)) st.overlay->open_quit_prompt();
        return;
    }
    if (st.overlay && st.overlay->handle_event(e)) {
        note_finger_dropped(e, "the overlay took the event");
        return;
    }
    const bool menu_blocked = st.overlay && st.overlay->blocks_game();
    // The system's back (GamePlay::system_back): a button the game names is pressed once, and the key is no keyboard use (the prompts
    // stay as they are).
    if (e.type == EventType::KeyDown && !(e.flags & input::kFlagRepeat) && e.u.key.scancode == SDL_SCANCODE_AC_BACK && !menu_blocked) {
        const GamePlay* gp = game_play();
        if (const Act a = gp && gp->system_back ? gp->system_back() : Act::None; a != Act::None) {
            NXLOG_I(kTag, "system back: %s", act_info(a).name);
            st.engine->pulse(a, now);
            return;
        }
    }
    // a finger is not the keyboard and mouse: the prompts stay as they are (touch_route.h)
    const MouseRoute touch_route = route_mouse(e.type == EventType::MouseButtonDown || e.type == EventType::MouseButtonUp || e.type == EventType::MouseMotion ? e.flags : 0);
    if ((e.type == EventType::KeyDown && !(e.flags & input::kFlagRepeat)) || (e.type == EventType::MouseButtonDown && touch_route.sets_last_device) || e.type == EventType::MouseWheel)
        st.last_dev = LastDevice::KeyboardMouse;
    switch (e.type) {
        case EventType::Quit:
            if (st.quit_on_close) quit_now("window closed");
            break;
        case EventType::KeyDown:
            if ((e.u.key.scancode == SDL_SCANCODE_RETURN || e.u.key.scancode == SDL_SCANCODE_KP_ENTER) && (e.mods & SDL_KMOD_ALT)) {
                if (!(e.flags & input::kFlagRepeat)) toggle_fullscreen();   // (nothing in split screen: the window keeps its half)
                return;
            }
            if (!(e.flags & input::kFlagRepeat)) mm::pointer().on_other_input();
            if (!(e.flags & input::kFlagRepeat) && !menu_blocked) st.engine->key(e.u.key.scancode, true, now);
            break;
        case EventType::KeyUp:
            st.engine->key(e.u.key.scancode, false, now);
            break;
        case EventType::MouseButtonDown:
            if (e.u.button.button == 1) st.mouse1 = true;
            st.jc2_buttons |= jc2_button_bit(e.u.button.button);
            if (!menu_blocked) mm::pointer().on_button(e.u.button.button, true, is_touch_event(e.flags));
            // Steam Input on a Steam Deck turns its touch screen into a mouse by default: no finger ever arrives, so a mouse click with
            // no touch screen known may have been a finger (once per run, Info)
            if (!is_touch_event(e.flags) && !st.touch_known && !st.deck_hint_logged && host_is_steam_deck()) {
                st.deck_hint_logged = true;
                NXLOG_I(kTag, "pointer click and no touch screen known on a Steam Deck: if that was the screen, Steam sends touch as a mouse; set the game's touch input in Steam to native for touch controls");
            }
            // While the Joy-Con 2 mouse owns the mouse in play, the left and right buttons belong to the device alone (the middle button stays
            // the mouse-mode key). A release is always passed on: it only matters when the press was seen before the device took over.
            if (!menu_blocked && touch_route.game_click && !(jc2_owns_clicks() && (e.u.button.button == 1 || e.u.button.button == 3))) st.engine->mouse_button(e.u.button.button, true, now);
            break;
        case EventType::MouseButtonUp:
            if (e.u.button.button == 1) st.mouse1 = false;
            st.jc2_buttons &= ~jc2_button_bit(e.u.button.button);
            mm::pointer().on_button(e.u.button.button, false);
            if (touch_route.game_click) st.engine->mouse_button(e.u.button.button, false, now);   // a finger's press never reached the engine, so neither does its release
            break;
        case EventType::MouseWheel: {
            if (menu_blocked) break;
            st.jc2_wheel_x += e.u.wheel.dx;
            st.jc2_wheel_y += e.u.wheel.dy;
            if (jc2_owns_clicks()) break;           // the wheel goes to the Joy-Con 2 mouse only
            const float dy = e.u.wheel.dy;
            // the map: the wheel zooms (the L and R buttons), a longer pulse than a button tap so one notch is a visible step
            if (dy != 0 && st.settings.mouse.menu_cursor && st.engine->context() == Ctx::Map && !(st.overlay && st.overlay->visible())) {
                st.engine->pulse(dy > 0 ? Act::BtnR : Act::BtnL, now, 160);
                break;
            }
            // over a slider's track in a menu the wheel steps the value (right is more) instead of moving the selection
            if (dy != 0 && st.settings.mouse.menu_cursor && mm::pointer().enabled() && game_menu_over_value()) {
                st.engine->pulse(dy > 0 ? Act::DpadRight : Act::DpadLeft, now);
                break;
            }
            const int n = std::max(1, static_cast<int>(std::lround(std::fabs(dy))));
            if (dy != 0) for (int i = 0; i < n; ++i) st.engine->wheel(dy > 0 ? 1 : -1, now);
            break;
        }
        case EventType::MouseMotion:
            if (!(e.flags & input::kFlagRelative)) {
                st.mouse_x = e.u.motion.x;
                st.mouse_y = e.u.motion.y;
                if (!menu_blocked) mm::pointer().on_motion(e.u.motion.x, e.u.motion.y);
                // moving the pointer over a menu counts as using the mouse (the prompts switch to keyboard icons); the raw motion of the aim in play does not
                if (!menu_blocked && st.settings.mouse.menu_cursor && mm::pointer().has_moved() && touch_route.sets_last_device) st.last_dev = LastDevice::KeyboardMouse;
            }
            break;
        case EventType::FingerDown:
            if (menu_blocked) note_finger_dropped(e, "the overlay blocks the game (a prompt or its menu is open)");
            if (menu_blocked || !st.fingers_wanted) break;
            st.fingers_dropped = false;
            // the same id still down is a lost lift (replaced); a lift not reported yet stays: the platform reuses ids (Android's first
            // pointer is always 0), and a finger can lift and land again between two GameHost::fingers calls
            std::erase_if(st.fingers, [&](const G::FingerRaw& f) { return f.id == e.u.finger.id && f.down; });
            if (st.fingers.size() < 16)
                st.fingers.push_back({e.u.finger.id, e.u.finger.x, e.u.finger.y, e.u.finger.x, e.u.finger.y, event_time(e, now), 0, true});
            break;
        case EventType::FingerMotion:
        case EventType::FingerUp:
            for (G::FingerRaw& f : st.fingers) {
                if (f.id != e.u.finger.id || !f.down) continue;
                f.x = e.u.finger.x;
                f.y = e.u.finger.y;
                f.down = e.type == EventType::FingerMotion;
                // never before its landing: the two times are converted from the event clock one call apart, and a landing and lift in
                // one burst of events could read in the wrong order (a tap's down time past its up time)
                if (!f.down) f.up_ns = std::max(event_time(e, now), f.down_ns);
            }
            break;
        case EventType::FingerCancel:
            for (G::FingerRaw& f : st.fingers)
                if (f.id == e.u.finger.id && f.down) f.down = false, f.canceled = true;
            break;
        case EventType::WindowFocusLost:
            for (G::FingerRaw& f : st.fingers)
                if (f.down) f.down = false, f.canceled = true;
            apply_window_mute();
            release_held(now);
            perf::note_focus(false);
            break;
        case EventType::WindowFocusGained:
            apply_window_mute();
            st.limiter.reset_schedule();
            perf::note_focus(true);
            break;
        case EventType::WindowRestored:
        case EventType::WindowMinimized:
            st.limiter.reset_schedule();
            break;
        case EventType::GamepadAdded:
            st.device_epoch++;
            {
                input::GamepadInfo infos[8];
                const char* name = "";
                const size_t n = input::gamepad_list(infos, 8);
                for (size_t i = 0; i < n; ++i)
                    if (infos[i].id == e.u.gamepad.id) name = infos[i].name;
                NXLOG_I(kTag, "controller %u connected: %s", static_cast<unsigned>(e.u.gamepad.id), name);
            }
            // a pad that replaces the one in use: the prompts follow its kind at once (without it they change at the first press)
            if (st.last_dev == LastDevice::Pad) st.last_pad_kind = static_cast<int>(input::gamepad_kind_of(e.u.gamepad.id));
            break;
        case EventType::GamepadButtonDown:
            if (e.u.gpbutton.button < 32) st.pad_presses[e.u.gpbutton.id].buttons |= uint32_t{1} << e.u.gpbutton.button;
            break;
        case EventType::GamepadAxis:
            if (const int t = e.u.gpaxis.axis - SDL_GAMEPAD_AXIS_LEFT_TRIGGER; t == 0 || t == 1) {
                G::PadPresses& p = st.pad_presses[e.u.gpaxis.id];
                if (e.u.gpaxis.value > p.trigger[t]) p.pulled[t] = std::max(p.pulled[t], e.u.gpaxis.value);
                p.trigger[t] = e.u.gpaxis.value;
            }
            break;
        case EventType::GamepadRemoved:
            st.device_epoch++;
            st.pad_presses.erase(e.u.gamepad.id);
            NXLOG_I(kTag, "controller %u disconnected", static_cast<unsigned>(e.u.gamepad.id));
            break;
        default: break;
    }
}

// Shortest gap between two rumble writes to the pads (30 per second).
constexpr uint64_t kRumbleMinGapNs = 1000000000ull / 30;

// The game's rumble on the device's own motor (os_android_vibrator.h) while no pad with motors is read. The two hands merge band by band
// (the stronger hand's amplitude and frequency), then into one strength and pitch (map_rumble_one_motor). Each call restarts the motor,
// so it is told only when the strength moves by more than kMotorStep or (on a motor that plays pitch) the pitch by more than 10 %, at
// most 30 times a second, and again every kMotorRefreshNs while it plays (each play lasts kMotorPlayMs, so a stall in the frame loop
// ends it).
constexpr float kMotorStep = 0.04f;
constexpr uint64_t kMotorRefreshNs = 200 * kMs;
constexpr uint32_t kMotorPlayMs = 300;

void device_motor(uint64_t now, bool pad_motors) {
    G& st = g();
    float hz = 0.f, s = 0.f;
    if (!pad_motors) {
        hid::VibrationValue v;
        v.amp_low = v.amp_high = 0.f;
        for (int h = 0; h < 2; ++h) {
            const float al = st.vib[h][0].load(), ah = st.vib[h][1].load();
            if (al > v.amp_low) { v.amp_low = al; v.freq_low = st.vib[h][2].load(); }
            if (ah > v.amp_high) { v.amp_high = ah; v.freq_high = st.vib[h][3].load(); }
        }
        s = map_rumble_one_motor(v, st.settings.pad, &hz);
        if (!os::vibrator::pitch()) hz = 0.f;   // a pitch change alone would restart a motor that cannot play it
    }
    if (s == 0.f && st.motor_strength == 0.f) return;
    const bool stop = s == 0.f;
    const bool moved = std::fabs(s - st.motor_strength) > kMotorStep || std::fabs(hz - st.motor_hz) > 0.1f * st.motor_hz;
    const bool due = now - st.motor_sent_ns >= kRumbleMinGapNs && (moved || now - st.motor_sent_ns >= kMotorRefreshNs);
    if (!stop && !due) return;
    os::vibrator::play(s, hz, kMotorPlayMs);
    st.motor_strength = s;
    st.motor_hz = hz;
    st.motor_sent_ns = now;
}

// Reads every pad this window plays (own_pads: all the open ones, or in split screen its one), merges them (buttons OR, the stick with the
// larger deflection wins) and publishes the result to the source.
void poll_pads(uint64_t now) {
    G& st = g();
    PadFrame pf;
    input::GamepadInfo infos[8];
    const size_t n = own_pads(infos, 8);
    bool have_six = false;
    uint16_t lo = 0, hi = 0;
    {
        const float l = std::max(st.vib[0][0].load(), st.vib[1][0].load()), h = std::max(st.vib[0][1].load(), st.vib[1][1].load());
        map_rumble(l, h, st.settings.pad, &lo, &hi);
    }
    const Ctx cx = st.engine ? st.engine->context() : Ctx::Menu;
    const bool look_ctx = cx == Ctx::Play;      // the right stick is a look only in play
    // Rumble goes to the pads at most 30 times a second, whatever the frame rate. The game sets its vibration every frame, and while it
    // rumbles (vacuuming, breaking, rolling) the value changes nearly every frame: at 100+ fps one write per change floods a driver that
    // forwards each write over Bluetooth (BetterJoy's virtual pad stops reading the controller and drops stick and button input, #374).
    // A change waits for the next slot; the newest value is the one sent.
    const bool rumble_slot = now - st.last_rumble_ns >= kRumbleMinGapNs;
    const bool rumble_changed = rumble_slot && (lo != st.rumble_lo || hi != st.rumble_hi);
    const bool rumble_refresh = (lo || hi) && now - st.last_rumble_ns > 100 * kMs;
    bool pad_motors = false;   // a pad that is read has motors; otherwise the device's own motor plays the rumble (touch controls)
    const uint32_t quit_combo = st.settings.quit.pad;
    bool quit_held = false, overlay_held = false;
    // [overlay] pad: the same combination as the quit one would open two things at once, so it is ignored (warned about once per pair)
    uint32_t overlay_combo = st.settings.overlay.pad;
    if (overlay_combo && overlay_combo == quit_combo) {
        static uint32_t warned = 0;
        if (warned != overlay_combo) {
            warned = overlay_combo;
            NXLOG_W(kTag, "[overlay] pad is the same combination as [quit] pad (%s): ignored, pick another", pad_combo_text(overlay_combo).c_str());
        }
        overlay_combo = 0;
    }
    for (size_t i = 0; i < n; ++i) {
        // [pad] controller: the other pads are not read at all (no input, no quit combination, no rumble). Not in split screen: the
        // window's one pad is [split] pad's (own_pads), and a number chosen for the whole PC would leave the other windows with none.
        if (!split_active() && st.settings.pad.controller > 0 && infos[i].player + 1 != st.settings.pad.controller) continue;
        platform::GamepadRaw raw;
        if (!platform::gamepad_poll(infos[i].id, &raw)) continue;
        // a press that began and ended since the last poll still counts for this one (PlaySource then keeps it until the game has read it)
        if (const auto it = st.pad_presses.find(infos[i].id); it != st.pad_presses.end()) {
            G::PadPresses& p = it->second;
            raw.buttons |= std::exchange(p.buttons, 0);
            for (int t = 0; t < 2; ++t) {
                int16_t& axis = raw.axes[SDL_GAMEPAD_AXIS_LEFT_TRIGGER + t];
                axis = std::max(axis, std::exchange(p.pulled[t], int16_t{0}));
            }
        }
        // the quit combination: every button of it held on this one pad (physical buttons, before [padmap])
        if (quit_combo && (pad_src_held(raw, st.settings.pad) & quit_combo) == quit_combo) quit_held = true;
        if (overlay_combo && (pad_src_held(raw, st.settings.pad) & overlay_combo) == overlay_combo) overlay_held = true;
        hid::NpadInput tmp;
        map_pad(raw, st.settings.pad, &tmp);
        {   // a pressed button or a stick well off centre makes this the pad the prompts follow
            auto off_centre = [](hid::StickValue v) { return static_cast<int64_t>(v.x) * v.x + static_cast<int64_t>(v.y) * v.y > 20000ll * 20000ll; };
            if (tmp.buttons != 0 || off_centre(tmp.left) || off_centre(tmp.right)) {
                st.last_dev = LastDevice::Pad;
                st.last_pad_kind = static_cast<int>(infos[i].kind);
                mm::pointer().on_other_input();
            }
        }
        LookStick look{tmp.right};
        if (look_ctx) look = adjust_look_stick(tmp.right, st.settings.pad);
        pf.buttons |= tmp.buttons;
        auto size2 = [](hid::StickValue v) { return static_cast<int64_t>(v.x) * v.x + static_cast<int64_t>(v.y) * v.y; };
        if (size2(tmp.left) > size2(pf.left)) pf.left = tmp.left;
        if (size2(look.stick) > size2(pf.right)) {
            pf.right = look.stick;
            pf.right_over = look.over;
        }
        if (!have_six) {
            float a[3], gy[3];
            if (platform::gamepad_sensors(infos[i].id, a, gy)) {
                map_sensors(a, gy, st.settings.pad, &pf.six);
                have_six = true;
            }
        }
        if (infos[i].rumble) pad_motors = true;
        if (rumble_changed || rumble_refresh) platform::gamepad_rumble(infos[i].id, lo, hi, 250);
    }
    if (rumble_changed || rumble_refresh) {
        st.rumble_lo = lo;
        st.rumble_hi = hi;
        st.last_rumble_ns = now;
    }
    device_motor(now, pad_motors);
    // The quit prompt opens on the rising edge of the combination. It opens before the overlay sees this poll, so the combination's buttons
    // are held back from now on (set_keyboard_pad below), and after the prompt closes until they are released. A button of it pressed alone a
    // poll earlier did reach the game.
    if (st.overlay && quit_held && !st.quit_combo_held) st.overlay->open_quit_prompt();
    st.quit_combo_held = quit_held;
    // The overlay menu toggles on the rising edge of its combination. Its buttons are held back from the game until released, so closing the
    // menu with them does not press them in the game.
    if (st.overlay && overlay_held && !st.overlay_combo_held && !st.overlay->quit_prompt_open() && !st.overlay->keyboard_open()) st.overlay->toggle();
    st.overlay_combo_held = overlay_held;
    if (overlay_held) pf.buttons = 0;
    // The on-screen keyboard and the quit prompt read the merged pad before it is held back; what it returns stays away from the game (everything while it is
    // open, then the button that closed it until it is released).
    if (st.overlay) {
        st.overlay->set_keyboard_abxy(st.settings.pad.label_abxy);
        pf.buttons &= ~st.overlay->set_keyboard_pad(pf.buttons, pf.left.x, pf.left.y);
    }
    // The settings menu or the on-screen keyboard is open: the pad does not reach the game (the keyboard and mouse are held back the same way in
    // handle_event).
    if (st.overlay && st.overlay->blocks_game()) {
        pf.buttons = 0;
        pf.left = hid::StickValue{};
        pf.right = hid::StickValue{};
        pf.right_over = 1.f;
    }
    st.source_owner->set_pad(pf);
}

}  // namespace detail
}  // namespace nxrt::play
