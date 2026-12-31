// SPDX-License-Identifier: GPL-3.0-or-later
// SDL3 platform layer (declarations in include/nxrt/platform.h): window, fullscreen, raw relative mouse, gamepad hot-plug,
// Vulkan surface, and the translation of SDL events into nxrt::input events (include/nxrt/input.h).
#include "nxrt/platform.h"

#include <SDL3/SDL.h>
#include <SDL3/SDL_vulkan.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

#if defined(__ANDROID__)
#include <condition_variable>
#include <mutex>
#include <thread>
#endif

#include "nxrt/config.h"
#include "nxrt/diag.h"
#include "nxrt/frame_limiter.h"
#include "nxrt/host_device.h"
#include "nxrt/input.h"
#include "nxrt/log.h"
#include "../os/os_android_display.h"
#include "../os/os_android_vkdriver.h"
#ifndef _WIN32
#include "../os/nx_os.h"   // nxos_set_message_box
#endif

#if defined(__ANDROID__)
#include <android/native_window.h>
#endif

#if defined(__APPLE__)
#include <mach-o/dyld.h>
#include <unistd.h>
#endif

namespace nxrt::platform {
namespace {

constexpr const char* kTag = "platform";
constexpr Uint64 kFullscreenWaitMs = 2000;

const char* mode_name(FullscreenMode m) {
    return m == FullscreenMode::Borderless ? "borderless" : m == FullscreenMode::Exclusive ? "exclusive" : "windowed";
}

// All SDL state lives in this file. Everything runs on the thread that created the window.
bool g_inited = false;
bool g_quit = false;
bool g_gamepads = false;
SDL_Window* g_window = nullptr;

struct OpenPad {
    SDL_JoystickID id;
    SDL_Gamepad* pad;
    input::GamepadInfo info{};      // what gamepad_set_info lists for it while it is not parked
    uint16_t raw_vid = 0, raw_pid = 0;   // from the pad's own GUID: a Steam virtual pad is 28de:11ff here
    uint16_t vid = 0, pid = 0;      // SDL_GetGamepadVendor / Product: for a Steam virtual pad, the pad behind it
    bool steam_hidden = false;      // in the list Steam Input hid from the game (steam_reveal)
    bool steam_virtual = false;     // Steam Input's virtual pad
    bool parked = false;            // steam_hidden while a Steam virtual pad stands for it: open for its sensors, not listed, not played
    SDL_JoystickID motion_from = 0; // steam_virtual: the parked pad whose sensors it reads (0: none)
};
std::vector<OpenPad> g_pads;
Uint64 g_last_pad_event_ms = 0;   // when SDL last reported a gamepad added or removed (pad_rescan's quiet check)

input::Event make_event(input::EventType type, uint64_t ts) {
    input::Event e;
    e.type = type;
    e.timestamp_ns = ts;
    return e;
}

bool window_flag(SDL_WindowFlags flag) { return g_window != nullptr && (SDL_GetWindowFlags(g_window) & flag) != 0; }

// SDL reports pointer positions in window coordinates; the input queue wants window pixels.
float pixel_density() {
    const float d = g_window ? SDL_GetWindowPixelDensity(g_window) : 0.f;
    return d > 0.f ? d : 1.f;
}

// The window's native surface as SDL publishes it: on Android the ANativeWindow, released when the activity goes to the background
// (surfaceDestroyed) and replaced by a new one on return; null for the life of a desktop window. Read from the render thread.
std::atomic<void*> g_surface_seen{nullptr};       // the last non-null one
std::atomic<uint64_t> g_surface_gen{0};
void* window_surface_handle() {
    return g_window ? SDL_GetPointerProperty(SDL_GetWindowProperties(g_window), SDL_PROP_WINDOW_ANDROID_WINDOW_POINTER, nullptr) : nullptr;
}
// True while a window that had a native surface has none (between surfaceDestroyed and surfaceCreated): nothing can be presented.
bool surface_gone() { return g_surface_seen.load() && !window_surface_handle(); }

// Client size in pixels, 0 x 0 while minimised, while the surface is gone, or without a window.
void current_pixel_size(int* w, int* h) {
    int pw = 0, ph = 0;
    if (g_window && !window_flag(SDL_WINDOW_MINIMIZED) && !surface_gone() && !SDL_GetWindowSizeInPixels(g_window, &pw, &ph)) pw = ph = 0;
#if defined(__ANDROID__)
    // SDL can report 0 x 0 when its surface event was missed at start (a surface lost and made again while the activity started): the
    // native window itself still knows its size (negative while it is dead)
    if (g_window && (pw <= 0 || ph <= 0) && !window_flag(SDL_WINDOW_MINIMIZED)) {
        if (auto* aw = static_cast<ANativeWindow*>(window_surface_handle())) {
            const int nw = ANativeWindow_getWidth(aw), nh = ANativeWindow_getHeight(aw);
            if (nw > 0 && nh > 0) { pw = nw; ph = nh; }
        }
    }
#endif
    if (w) *w = pw;
    if (h) *h = ph;
}

// Copies a UTF-8 string into a fixed buffer, never splitting a multi-byte character, always NUL terminated.
void copy_utf8(char* dst, size_t cap, const char* src) {
    const size_t len = src ? std::strlen(src) : 0;
    size_t n = len < cap - 1 ? len : cap - 1;
    if (n < len) {
        while (n > 0 && (static_cast<unsigned char>(src[n]) & 0xC0) == 0x80) --n;
    }
    if (n) std::memcpy(dst, src, n);
    dst[n] = '\0';
}

// The open pad with this id, or nullptr.
SDL_Gamepad* find_pad(uint32_t id) {
    for (const OpenPad& p : g_pads) {
        if (p.id == id) return p.pad;
    }
    return nullptr;
}

OpenPad* find_open(SDL_JoystickID id) {
    for (OpenPad& p : g_pads) {
        if (p.id == id) return &p;
    }
    return nullptr;
}

// ---- Steam Input's hidden pads ------------------------------------------------------------------------------------------------
// Steam Input (native Linux) hides the physical pads it remaps: it lists them in SDL_GAMECONTROLLER_IGNORE_DEVICES ("0xVVVV/0xPPPP,...")
// and gives the game its virtual pad (28de:11ff) instead. That pad has no motion sensors, so the gyro was lost under Steam. So the
// list is read and cleared before SDL_Init, the hidden pads are opened too, and while a
// virtual pad stands for one (its SDL_GetGamepadVendor / Product, which SDL takes from Steam's virtual pad info, name the hidden pad) the
// hidden pad is parked: not listed, so its buttons are not read twice, but its sensors serve the virtual pad. With no virtual pad for it
// (Steam Input off for this game, or the virtual pad not there yet) the hidden pad is listed and plays like any pad.
// Under Proton nothing changes: SDL inside Wine does not filter by the list (SDL_ShouldIgnoreGamepad), and Wine's own bus already applied it.
struct VidPid {
    uint16_t vid, pid;
};
std::vector<VidPid> g_steam_hidden;

bool steam_hidden_id(uint16_t vid, uint16_t pid) {
    for (const VidPid& h : g_steam_hidden)
        if (h.vid == vid && h.pid == pid) return true;
    return false;
}

#if defined(__linux__) && !defined(__ANDROID__)
// Reads Steam's list into g_steam_hidden and clears it for SDL. Before SDL_Init (SDL reads the hint when the joystick subsystem starts).
void steam_reveal() {
    const char* list = std::getenv(SDL_HINT_GAMECONTROLLER_IGNORE_DEVICES);
    if (!list || !*list) return;
    const char* p = list;
    while (*p) {
        char* end = nullptr;
        const unsigned long vid = std::strtoul(p, &end, 0);
        if (end == p || *end != '/') break;
        p = end + 1;
        const unsigned long pid = std::strtoul(p, &end, 0);
        if (end == p) break;
        if (vid <= 0xffff && pid <= 0xffff) g_steam_hidden.push_back({static_cast<uint16_t>(vid), static_cast<uint16_t>(pid)});
        p = end;
        while (*p == ',' || *p == ' ') ++p;
    }
    SDL_SetHintWithPriority(SDL_HINT_GAMECONTROLLER_IGNORE_DEVICES, "", SDL_HINT_OVERRIDE);
    NXLOG_I(kTag, "Steam Input hides %zu pad id(s) from the game (%s): opened as well, for the gyro of the Steam virtual pad that stands for them",
            g_steam_hidden.size(), list);
}
#endif

// Lists or unlists one pad, with the event play mode counts devices by.
void set_listed(OpenPad& p, bool listed, uint64_t ts) {
    input::Event e = make_event(listed ? input::EventType::GamepadAdded : input::EventType::GamepadRemoved, ts);
    e.u.gamepad.id = p.id;
    if (listed) input::gamepad_set_info(p.info);
    else input::gamepad_remove_info(p.id);
    input::queue_push(e);
}

bool has_motion(SDL_Gamepad* pad) {
    return SDL_GamepadHasSensor(pad, SDL_SENSOR_ACCEL) && SDL_GamepadHasSensor(pad, SDL_SENSOR_GYRO);
}

// Pairs every Steam virtual pad with the hidden pad behind it, parks the paired hidden pads and lists the others again. After every open
// and close; a no-op without hidden pads. Each change is logged (the next tester log shows which pad's gyro the game reads).
void update_parking(uint64_t ts) {
    if (g_steam_hidden.empty()) return;
    for (OpenPad& v : g_pads) {
        if (!v.steam_virtual) continue;
        SDL_JoystickID from = 0;
        for (const OpenPad& h : g_pads) {
            if (!h.steam_hidden || h.vid != v.vid || h.pid != v.pid) continue;
            bool taken = false;   // two pads of one model: one hidden pad per virtual pad
            for (const OpenPad& o : g_pads)
                if (&o != &v && o.steam_virtual && o.motion_from == h.id) taken = true;
            if (!taken) {
                from = h.id;
                break;
            }
        }
        if (from == v.motion_from) continue;
        v.motion_from = from;
        const OpenPad* h = find_open(from);
        v.info.gyro = has_motion(v.pad) || (h && has_motion(h->pad));
        input::gamepad_set_info(v.info);
        if (h)
            NXLOG_I(kTag, "gamepad %u (Steam virtual pad for %04x:%04x) reads the motion sensors of hidden gamepad %u \"%s\" (gyro=%d)",
                    static_cast<unsigned>(v.id), v.vid, v.pid, static_cast<unsigned>(h->id), h->info.name, has_motion(h->pad) ? 1 : 0);
        else
            NXLOG_I(kTag, "gamepad %u (Steam virtual pad for %04x:%04x): no hidden pad behind it is open, no gyro", static_cast<unsigned>(v.id), v.vid, v.pid);
    }
    for (OpenPad& h : g_pads) {
        if (!h.steam_hidden) continue;
        bool behind = false;
        for (const OpenPad& v : g_pads)
            if (v.steam_virtual && v.motion_from == h.id) behind = true;
        if (behind == h.parked) continue;
        h.parked = behind;
        set_listed(h, !behind, ts);
        NXLOG_I(kTag, "hidden gamepad %u \"%s\" %s", static_cast<unsigned>(h.id), h.info.name,
                behind ? "parked: its Steam virtual pad plays, it gives the gyro" : "plays itself: no Steam virtual pad stands for it");
    }
}

// Face positions in GamepadRaw::face_label order: SOUTH, EAST, WEST, NORTH.
constexpr SDL_GamepadButton kFaceButtons[4] = {SDL_GAMEPAD_BUTTON_SOUTH, SDL_GAMEPAD_BUTTON_EAST, SDL_GAMEPAD_BUTTON_WEST,
                                               SDL_GAMEPAD_BUTTON_NORTH};

// Maps the label printed on face position p to a GamepadRaw::face_label code (0 A, 1 B, 2 X, 3 Y). Unknown labels keep
// the position default {0,1,2,3}[p], which equals p.
uint8_t face_code(SDL_GamepadButtonLabel label, int p) {
    switch (label) {
        case SDL_GAMEPAD_BUTTON_LABEL_A:
        case SDL_GAMEPAD_BUTTON_LABEL_CROSS:
            return 0;
        case SDL_GAMEPAD_BUTTON_LABEL_B:
        case SDL_GAMEPAD_BUTTON_LABEL_CIRCLE:
            return 1;
        case SDL_GAMEPAD_BUTTON_LABEL_X:
        case SDL_GAMEPAD_BUTTON_LABEL_SQUARE:
            return 2;
        case SDL_GAMEPAD_BUTTON_LABEL_Y:
        case SDL_GAMEPAD_BUTTON_LABEL_TRIANGLE:
            return 3;
        default:
            return static_cast<uint8_t>(p);
    }
}

void read_face_labels(SDL_Gamepad* pad, uint8_t out[4]) {
    for (int p = 0; p < 4; ++p) {
        out[p] = face_code(SDL_GetGamepadButtonLabel(pad, kFaceButtons[p]), p);
    }
}

// Maps SDL's controller type to the families the prompt feature knows; anything else (standard, unknown, virtual...) is Other.
input::PadKind pad_kind(SDL_Gamepad* pad) {
    switch (SDL_GetGamepadType(pad)) {
        case SDL_GAMEPAD_TYPE_XBOX360:
        case SDL_GAMEPAD_TYPE_XBOXONE:
            return input::PadKind::Xbox;
        case SDL_GAMEPAD_TYPE_PS3:
        case SDL_GAMEPAD_TYPE_PS4:
        case SDL_GAMEPAD_TYPE_PS5:
            return input::PadKind::PlayStation;
        case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_PRO:
        case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_LEFT:
        case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_RIGHT:
        case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_PAIR:
            return input::PadKind::Switch;
        case SDL_GAMEPAD_TYPE_STEAM:
            return input::PadKind::Steam;
        default:
            // Valve's second-generation Steam Controller: not sure SDL tags it SDL_GAMEPAD_TYPE_STEAM, so go by the vendor id as well.
            if (SDL_GetGamepadVendor(pad) == 0x28DE) return input::PadKind::Steam;
            return input::PadKind::Other;
    }
}

const char* pad_kind_name(input::PadKind k) {
    switch (k) {
        case input::PadKind::Xbox: return "Xbox";
        case input::PadKind::PlayStation: return "PlayStation";
        case input::PadKind::Switch: return "Switch";
        case input::PadKind::Steam: return "Steam";
        default: return "other";
    }
}

#if defined(__ANDROID__)
// A pad whose triggers are plain keys (KEYCODE_BUTTON_L2 / R2, no analog axis): SDL reports them as joystick buttons 15 and 16
// (SDL_sysjoystick.c keycode_to_SDL), but the mapping it makes for the pad names only trigger axes, so ZL and ZR did nothing. The two keys
// are added to the pad's mapping where a trigger has no source; SDL then reports them as a fully pulled trigger, events included. A pad with
// trigger axes, or whose mapping uses these buttons for something else, keeps its mapping.
void map_trigger_keys(SDL_JoystickID id, SDL_Gamepad* pad) {
    struct Key { SDL_GamepadAxis axis; int button; const char *source, *entry; };
    static constexpr Key kKeys[] = {{SDL_GAMEPAD_AXIS_LEFT_TRIGGER, 15, ":b15", "lefttrigger:b15,"}, {SDL_GAMEPAD_AXIS_RIGHT_TRIGGER, 16, ":b16", "righttrigger:b16,"}};
    char* now = SDL_GetGamepadMapping(pad);
    if (!now) return;
    std::string mapping = now;
    SDL_free(now);
    if (!mapping.empty() && mapping.back() != ',') mapping += ',';
    const int buttons = SDL_GetNumJoystickButtons(SDL_GetGamepadJoystick(pad));
    std::string added;
    for (const Key& k : kKeys)
        if (!SDL_GamepadHasAxis(pad, k.axis) && k.button < buttons && mapping.find(k.source) == std::string::npos) added += k.entry;
    if (added.empty()) return;
    const bool ok = SDL_SetGamepadMapping(id, (mapping + added).c_str());
    NXLOG_I(kTag, "gamepad %u: no trigger axis, its trigger keys are mapped (%s)%s%s", static_cast<unsigned>(id), added.c_str(), ok ? "" : ": failed: ",
            ok ? "" : SDL_GetError());
}
#endif

// Opens a gamepad that SDL reports as added and fills its info entry.
void gamepad_opened(SDL_JoystickID id, uint64_t ts) {
    for (const OpenPad& p : g_pads) {
        if (p.id == id) return;  // duplicate notification for a pad already open
    }
    SDL_Gamepad* pad = SDL_OpenGamepad(id);
    if (!pad) {
        NXLOG_W(kTag, "gamepad %u: open failed: %s", static_cast<unsigned>(id), SDL_GetError());
        return;
    }
#if defined(__ANDROID__)
    map_trigger_keys(id, pad);
#endif
    OpenPad op{id, pad};
    SDL_GetJoystickGUIDInfo(SDL_GetGamepadGUIDForID(id), &op.raw_vid, &op.raw_pid, nullptr, nullptr);
    op.vid = SDL_GetGamepadVendor(pad);
    op.pid = SDL_GetGamepadProduct(pad);
    op.steam_virtual = op.raw_vid == 0x28de && op.raw_pid == 0x11ff;
    op.steam_hidden = !op.steam_virtual && steam_hidden_id(op.raw_vid, op.raw_pid);

    input::GamepadInfo& info = op.info;
    info.id = id;
    const char* name = SDL_GetGamepadName(pad);
    const char* shown = name ? name : "unknown";
    const size_t n = std::strlen(shown) < sizeof info.name - 1 ? std::strlen(shown) : sizeof info.name - 1;
    std::memcpy(info.name, shown, n);
    const SDL_PropertiesID props = SDL_GetGamepadProperties(pad);
    info.rumble = props != 0 && SDL_GetBooleanProperty(props, SDL_PROP_GAMEPAD_CAP_RUMBLE_BOOLEAN, false);
    info.gyro = SDL_GamepadHasSensor(pad, SDL_SENSOR_GYRO);
    info.kind = pad_kind(pad);
    info.player = SDL_GetGamepadPlayerIndex(pad);

    NXLOG_I(kTag, "gamepad %u added: \"%s\" kind=%s rumble=%d gyro=%d player=%d id=%04x:%04x%s", static_cast<unsigned>(id), info.name,
            pad_kind_name(info.kind), info.rumble ? 1 : 0, info.gyro ? 1 : 0, info.player + 1, op.vid, op.pid,
            op.steam_virtual ? " (Steam virtual pad)" : op.steam_hidden ? " (hidden by Steam Input)" : "");
    // Motion sensors: enabled when the pad has them, skipped silently when it does not.
    const bool accel_on =
        SDL_GamepadHasSensor(pad, SDL_SENSOR_ACCEL) && SDL_SetGamepadSensorEnabled(pad, SDL_SENSOR_ACCEL, true);
    const bool gyro_on = SDL_GamepadHasSensor(pad, SDL_SENSOR_GYRO) && SDL_SetGamepadSensorEnabled(pad, SDL_SENSOR_GYRO, true);
    uint8_t labels[4] = {0, 1, 2, 3};
    read_face_labels(pad, labels);
    NXLOG_I(kTag, "gamepad %u sensors: accel=%d gyro=%d labels=%d%d%d%d", static_cast<unsigned>(id), accel_on ? 1 : 0,
            gyro_on ? 1 : 0, labels[0], labels[1], labels[2], labels[3]);

    // A hidden pad starts parked: listed only if no Steam virtual pad stands for it (update_parking), so it never shows as a second pad.
    op.parked = op.steam_hidden;
    g_pads.push_back(op);
    if (!op.parked) set_listed(g_pads.back(), true, ts);
    update_parking(ts);
}

// Closes a gamepad that SDL reports as removed and drops its info entry.
void gamepad_closed(SDL_JoystickID id, uint64_t ts) {
    for (auto it = g_pads.begin(); it != g_pads.end(); ++it) {
        if (it->id != id) continue;
        const bool listed = !it->parked;
        if (listed) set_listed(*it, false, ts);
        SDL_CloseGamepad(it->pad);
        g_pads.erase(it);
        NXLOG_I(kTag, "gamepad %u removed%s", static_cast<unsigned>(id), listed ? "" : " (it was parked behind a Steam virtual pad)");
        update_parking(ts);   // its virtual pad loses the gyro, or its hidden pad plays itself again
        return;
    }
}

#ifdef _WIN32
// Bit n set = XInput user slot n has a pad. xinput1_4 is loaded through SDL, so this file needs no windows.h.
uint32_t xinput_slots() {
    using GetState = unsigned long (*)(unsigned long, void*);
    static GetState get = [] {
        SDL_SharedObject* lib = SDL_LoadObject("xinput1_4.dll");
        return lib ? reinterpret_cast<GetState>(SDL_LoadFunction(lib, "XInputGetState")) : nullptr;
    }();
    uint32_t mask = 0;
    for (unsigned long slot = 0; get && slot < 4; ++slot) {
        unsigned char state[32] = {};   // XINPUT_STATE is 16 bytes
        if (get(slot, state) == 0) mask |= 1u << slot;
    }
    return mask;
}

// SDL only rescans when its backend says a device changed. Under Wine (Proton on SteamOS) nothing says it, so a pad switched off and on
// again stayed unseen until a restart (#226). So: when the XInput slots change and SDL has reported no gamepad add or remove for two
// seconds, the gamepad subsystem is restarted, which rescans every backend (the pads present come back as SDL_EVENT_GAMEPAD_ADDED). On
// Windows SDL reports the change itself within milliseconds, so this never fires there.
// ponytail: XInput slots only (Xbox pads, the Steam Input virtual pad); a pad Wine shows only as HID still needs a restart.
void pad_rescan(uint64_t ts) {
    static Uint64 next_ms = 0;
    static uint32_t last = ~0u;
    const Uint64 now = SDL_GetTicks();
    if (now < next_ms) return;
    next_ms = now + 1000;
    const uint32_t slots = xinput_slots();
    const bool changed = last != ~0u && slots != last;
    last = slots;
    if (!changed || !g_gamepads || now - g_last_pad_event_ms < 2000) return;
    NXLOG_I(kTag, "XInput slots changed and SDL reported nothing: rescanning gamepads");
    while (!g_pads.empty()) gamepad_closed(g_pads.back().id, ts);
    SDL_QuitSubSystem(SDL_INIT_GAMEPAD | SDL_INIT_JOYSTICK);
    if (!SDL_InitSubSystem(SDL_INIT_GAMEPAD | SDL_INIT_JOYSTICK)) NXLOG_W(kTag, "gamepad rescan failed: %s", SDL_GetError());
}
#endif

// A touch screen's device: SDL lists it as direct. Not SDL's own direct devices that are no screen: the mouse's (SDL_MOUSE_TOUCHID,
// mouse clicks as touches) and, on desktop, the pen's (SDL_PEN_TOUCHID, SDL_pen.c registers it direct for a pen tablet's strokes). On
// Android the pen is on the phone's own screen (an S Pen): its touches are fingers there.
bool screen_touch(SDL_TouchID id, SDL_TouchDeviceType type) {
    if (type != SDL_TOUCH_DEVICE_DIRECT || id == SDL_MOUSE_TOUCHID) return false;
#if !defined(__ANDROID__)
    if (id == SDL_PEN_TOUCHID) return false;
#endif
    return true;
}

// Turns one SDL event into zero or one nxrt input events and updates the quit flag.
void translate(const SDL_Event& ev) {
    const uint64_t ts = ev.common.timestamp;
    switch (ev.type) {
        case SDL_EVENT_QUIT:
        case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
            g_quit = true;
            input::queue_push(make_event(input::EventType::Quit, ts));
            break;

        case SDL_EVENT_KEY_DOWN:
        case SDL_EVENT_KEY_UP: {
            input::Event e = make_event(
                ev.type == SDL_EVENT_KEY_DOWN ? input::EventType::KeyDown : input::EventType::KeyUp, ts);
            e.flags = static_cast<uint8_t>(ev.key.repeat ? input::kFlagRepeat : 0);
            e.mods = ev.key.mod;
            e.u.key.scancode = static_cast<int32_t>(ev.key.scancode);
            e.u.key.keycode = static_cast<int32_t>(ev.key.key);
            input::queue_push(e);
            break;
        }

        case SDL_EVENT_TEXT_INPUT: {
            input::Event e = make_event(input::EventType::Text, ts);
            copy_utf8(e.u.text.utf8, sizeof e.u.text.utf8, ev.text.text);
            input::queue_push(e);
            break;
        }

        case SDL_EVENT_MOUSE_MOTION: {
            const bool rel = relative_mouse();
            const float d = pixel_density();
            input::Event e = make_event(input::EventType::MouseMotion, ts);
            e.flags = static_cast<uint8_t>((rel ? input::kFlagRelative : 0) | (ev.motion.which == SDL_TOUCH_MOUSEID ? input::kFlagTouch : 0));
            e.u.motion.dx = ev.motion.xrel;
            e.u.motion.dy = ev.motion.yrel;
            e.u.motion.x = ev.motion.x * d;
            e.u.motion.y = ev.motion.y * d;
            if (rel && (ev.motion.which != SDL_TOUCH_MOUSEID || input::mouse_touch_aim())) input::mouse_delta_add(ev.motion.xrel, ev.motion.yrel);
            input::queue_push(e);
            break;
        }

        case SDL_EVENT_MOUSE_BUTTON_DOWN:
        case SDL_EVENT_MOUSE_BUTTON_UP: {
            const float d = pixel_density();
            input::Event e = make_event(
                ev.type == SDL_EVENT_MOUSE_BUTTON_DOWN ? input::EventType::MouseButtonDown : input::EventType::MouseButtonUp,
                ts);
            e.mods = SDL_GetModState();
            if (ev.button.which == SDL_TOUCH_MOUSEID) e.flags = input::kFlagTouch;
            e.u.button.button = ev.button.button;
            e.u.button.clicks = ev.button.clicks;
            e.u.button.x = ev.button.x * d;
            e.u.button.y = ev.button.y * d;
            input::queue_push(e);
            break;
        }

        // Every finger of a touch screen, next to the mouse events SDL makes from the first one (kFlagTouch): multi-touch gestures need them.
        case SDL_EVENT_FINGER_DOWN:
        case SDL_EVENT_FINGER_UP:
        case SDL_EVENT_FINGER_CANCELED:
        case SDL_EVENT_FINGER_MOTION: {
            // Only a touch screen's fingers (screen_touch): a touchpad's, a pen tablet's or the mouse's are not on the picture. A lift or
            // cancel from a device already removed (type invalid) still passes, or its finger would stay down.
            const SDL_TouchDeviceType type = SDL_GetTouchDeviceType(ev.tfinger.touchID);
            const bool ending = ev.type == SDL_EVENT_FINGER_UP || ev.type == SDL_EVENT_FINGER_CANCELED;
            if (!screen_touch(ev.tfinger.touchID, type) && !(ending && type == SDL_TOUCH_DEVICE_INVALID)) {
                static std::vector<SDL_TouchID> logged;   // main thread (the event pump)
                if (std::find(logged.begin(), logged.end(), ev.tfinger.touchID) == logged.end()) {
                    logged.push_back(ev.tfinger.touchID);
                    NXLOG_I(kTag, "touch device %llu is not a screen (type %d): its fingers are ignored",
                            static_cast<unsigned long long>(ev.tfinger.touchID), static_cast<int>(type));
                }
                break;
            }
            int w = 0, h = 0;
            pixel_size(&w, &h);
            input::Event e = make_event(ev.type == SDL_EVENT_FINGER_DOWN       ? input::EventType::FingerDown
                                        : ev.type == SDL_EVENT_FINGER_MOTION   ? input::EventType::FingerMotion
                                        : ev.type == SDL_EVENT_FINGER_CANCELED ? input::EventType::FingerCancel
                                                                               : input::EventType::FingerUp, ts);
            e.u.finger.id = ev.tfinger.fingerID;
            e.u.finger.x = ev.tfinger.x * static_cast<float>(w);
            e.u.finger.y = ev.tfinger.y * static_cast<float>(h);
            input::queue_push(e);
            break;
        }

        case SDL_EVENT_MOUSE_WHEEL: {
            input::Event e = make_event(input::EventType::MouseWheel, ts);
            e.u.wheel.dx = ev.wheel.x;
            e.u.wheel.dy = ev.wheel.y;
            input::queue_push(e);
            break;
        }

        case SDL_EVENT_GAMEPAD_ADDED:
            g_last_pad_event_ms = SDL_GetTicks();
            gamepad_opened(ev.gdevice.which, ts);
            break;

        case SDL_EVENT_GAMEPAD_REMOVED:
            g_last_pad_event_ms = SDL_GetTicks();
            gamepad_closed(ev.gdevice.which, ts);
            break;

        case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
        case SDL_EVENT_GAMEPAD_BUTTON_UP: {
            input::Event e = make_event(ev.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN ? input::EventType::GamepadButtonDown
                                                                                 : input::EventType::GamepadButtonUp,
                                        ts);
            e.u.gpbutton.id = ev.gbutton.which;
            e.u.gpbutton.button = ev.gbutton.button;
            input::queue_push(e);
            break;
        }

        case SDL_EVENT_GAMEPAD_AXIS_MOTION: {
            input::Event e = make_event(input::EventType::GamepadAxis, ts);
            e.u.gpaxis.id = ev.gaxis.which;
            e.u.gpaxis.axis = ev.gaxis.axis;
            e.u.gpaxis.value = ev.gaxis.value;
            input::queue_push(e);
            break;
        }

        case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED: {
            input::Event e = make_event(input::EventType::WindowResized, ts);
            e.u.window.w = ev.window.data1;
            e.u.window.h = ev.window.data2;
            input::queue_push(e);
            break;
        }

        case SDL_EVENT_WINDOW_FOCUS_GAINED:
            input::queue_push(make_event(input::EventType::WindowFocusGained, ts));
            break;

        case SDL_EVENT_WINDOW_FOCUS_LOST:
            input::queue_push(make_event(input::EventType::WindowFocusLost, ts));
            break;

        case SDL_EVENT_WINDOW_MINIMIZED:
            input::queue_push(make_event(input::EventType::WindowMinimized, ts));
            break;

        case SDL_EVENT_WINDOW_RESTORED:
            input::queue_push(make_event(input::EventType::WindowRestored, ts));
            break;

        case SDL_EVENT_WINDOW_ENTER_FULLSCREEN:
        case SDL_EVENT_WINDOW_LEAVE_FULLSCREEN: {
            input::Event e = make_event(input::EventType::WindowFullscreenChanged, ts);
            e.flags = static_cast<uint8_t>(ev.type == SDL_EVENT_WINDOW_ENTER_FULLSCREEN ? input::kFlagFullscreen : 0);
            current_pixel_size(&e.u.window.w, &e.u.window.h);
            input::queue_push(e);
            break;
        }

        default:
            break;
    }
}

#ifndef _WIN32
// Any thread but, on a Mac, only the main one: macOS ends a program that opens a window from another.
void show_message(const char* caption, const char* text) {
#ifdef __APPLE__
    if (!SDL_IsMainThread()) return;
#endif
    if (!SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, caption, text, nullptr)) NXLOG_W(kTag, "message box: %s", SDL_GetError());
}
#endif

// Phones (SDL's Android and iOS back ends; desktop SDL never sends these events). A watch runs while SDL queues the event, which matters:
// on Android the pump that queues WILL_ENTER_BACKGROUND then blocks the thread that pumps (the game's main thread) until the app is back
// (SDL_HINT_ANDROID_BLOCK_ON_PAUSE, default on), so the game is paused while hidden, as Android expects, and SDL pauses the audio. Nothing
// is presented meanwhile: the watchdog and the hitch log are told, so a return is neither a freeze report nor a hitch.
bool SDLCALL app_state_watch(void*, SDL_Event* ev) {
    static Uint64 hidden_at = 0;   // the pumping thread only
    switch (ev->type) {
        case SDL_EVENT_WILL_ENTER_BACKGROUND:
            hidden_at = SDL_GetTicks();
            diag_set_suspended(true);
            NXLOG_I(kTag, "the app goes to the background: the game waits until it is back");
            break;
        case SDL_EVENT_DID_ENTER_FOREGROUND:
            diag_set_suspended(false);
            NXLOG_I(kTag, "the app is back from the background after %.1f s", static_cast<double>(SDL_GetTicks() - hidden_at) / 1000.0);
            break;
        case SDL_EVENT_LOW_MEMORY:     // Android: every onTrimMemory / onLowMemory
            NXLOG_I(kTag, "low memory signal from the OS");
            break;
        default:
            break;
    }
    return true;
}

}  // namespace

// ---- lifecycle ----------------------------------------------------------------------------------------------------

bool init(const InitOptions& opt) {
    if (g_inited) return true;
#if defined(__APPLE__)
    // SDL loads libvulkan.1.dylib through dyld's search paths, not the executable's, so a window fails with "Failed to load
    // Vulkan Portability library" although the runtime's own copy (vk_device.cpp: @executable_path/libvulkan.1.dylib) is
    // right there. Point SDL at that file; a system-wide SDK or an explicit SDL_VULKAN_LIBRARY still wins.
    if (!std::getenv("SDL_VULKAN_LIBRARY")) {
        char exe[4096];
        uint32_t n = sizeof exe;
        if (::_NSGetExecutablePath(exe, &n) == 0) {
            char real[4096];
            const char* dir = ::realpath(exe, real) ? real : exe;
            std::string lib(dir);
            const size_t slash = lib.find_last_of('/');
            lib.erase(slash == std::string::npos ? 0 : slash);
            lib += "/libvulkan.1.dylib";
            if (::access(lib.c_str(), R_OK) == 0) ::setenv("SDL_VULKAN_LIBRARY", lib.c_str(), 1);
        }
    }
#endif
#if defined(__linux__)
    // Steam Input (the Steam Controller, and any pad Steam remaps) only feeds the game's window when Steam can see it, which
    // it can through X11 (XWayland) but not on a native Wayland surface; SDL 3 picks Wayland first on a compositor such as
    // KDE Plasma 6, and the pad goes silent. Steam sets SteamGameId
    // for its own games and non-Steam shortcuts alike. A hint only: SDL_VIDEO_DRIVER from the player still wins.
    // The same order for a caller that places its window (place_window): Wayland has no protocol for a window to set its position.
    if (opt.place_windows || std::getenv("SteamGameId") || std::getenv("SteamAppId")) SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "x11,wayland");
#endif
    // Hints must be set before SDL_Init. Raw, unaccelerated relative mouse.
    SDL_SetHint(SDL_HINT_MOUSE_RELATIVE_SYSTEM_SCALE, "0");
    SDL_SetHint(SDL_HINT_MOUSE_RELATIVE_SPEED_SCALE, "1");
    // Native Linux under Steam: the pads stop reporting while the window has no focus, so Steam's overlay and Quick Access menu get the
    // presses alone (they reached the game as well). Steam sets SteamGameId / SteamOverlayGameId for its games and non-Steam shortcuts.
    // Windows (and Proton, whose window focus is Wine's) is unchanged;
    // split screen keeps them, every window but one is unfocused there (InitOptions::unfocused_pads).
    bool background_pads = true;
#if defined(__linux__) && !defined(__ANDROID__)
    const bool under_steam = std::getenv("SteamGameId") || std::getenv("SteamOverlayGameId");
    background_pads = opt.unfocused_pads || !under_steam;
    NXLOG_I(kTag, "gamepads while the window has no focus: %s (%s)", background_pads ? "read" : "not read",
            opt.unfocused_pads ? "split screen" : under_steam ? "under Steam: its overlay takes them" : "not under Steam");
    if (opt.gamepads && opt.pad_motion) steam_reveal();
#endif
    SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, background_pads ? "1" : "0");
    // Phones and tablets (SDL's Android and iOS back ends read it; desktop ignores it): the game is landscape only, either way
    // up, unless the Android app's Portrait screen setting is on (NXRT_ANDROID_PORTRAIT, set by GameActivity): then portrait, either
    // way up. Without it SDL picks the orientation from the window's requested size.
    SDL_SetHint(SDL_HINT_ORIENTATIONS, landscape_only() ? "LandscapeLeft LandscapeRight" : "Portrait PortraitUpsideDown");
#ifdef _WIN32
    // With libusb-1.0.dll beside the exe (#522) SDL_Init opens libusb and reads the descriptors of every USB device; on some PCs one
    // never answers and the game hung before its window (frame count 0). On Windows SDL needs libusb only for Nintendo's own
    // devices (SDL_libusb_required: the GameCube adapter, the Switch 2 Joy-Con, Pro and GameCube controllers), so libusb is loaded
    // only when a Nintendo USB device is plugged in at start. SDL_HIDAPI_LIBUSB in the environment still wins (SDL: an env var
    // beats a normal-priority hint).
    // ponytail: read once at start; a Nintendo pad plugged in later over USB needs a restart to be seen through libusb.
    SDL_SetHint(SDL_HINT_HIDAPI_LIBUSB, nxrt::host_usb_vendor_present(0x057e) ? "1" : "0");
#endif

    SDL_InitFlags flags = SDL_INIT_VIDEO | SDL_INIT_EVENTS;
    if (opt.gamepads) flags |= SDL_INIT_JOYSTICK | SDL_INIT_GAMEPAD;
    if (!SDL_Init(flags)) {
        NXLOG_E(kTag, "SDL_Init failed: %s", SDL_GetError());
        return false;
    }
    g_inited = true;
    g_quit = false;
    g_gamepads = opt.gamepads;
    SDL_AddEventWatch(app_state_watch, nullptr);
    const int v = SDL_GetVersion();
    const char* video = SDL_GetCurrentVideoDriver();   // wayland or x11 decides what the window system can say about HDR
    NXLOG_I(kTag, "SDL %d.%d.%d initialised (video %s, gamepads %s)", SDL_VERSIONNUM_MAJOR(v), SDL_VERSIONNUM_MINOR(v),
            SDL_VERSIONNUM_MICRO(v), video ? video : "none", opt.gamepads ? "on" : "off");
#ifndef _WIN32
    // the runtime's message boxes (a lost graphics device); a run without a screen has nobody to close one
    const std::string driver = video ? video : "";
    if (!driver.empty() && driver != "dummy" && driver != "offscreen") nxos_set_message_box(show_message);
#endif
    return true;
}

void shutdown() {
    if (!g_inited) return;
#ifndef _WIN32
    nxos_set_message_box(nullptr);
#endif
    destroy_window();
    for (const OpenPad& p : g_pads) {
        SDL_CloseGamepad(p.pad);
        input::gamepad_remove_info(p.id);
    }
    g_pads.clear();
    SDL_Quit();
    g_inited = false;
    NXLOG_I(kTag, "shutdown");
}

bool initialised() { return g_inited; }

// ---- window -----------------------------------------------------------------------------------------------------

bool create_window(const WindowDesc& desc) {
    if (!g_inited && !init()) return false;
    if (g_window) destroy_window();  // one window at a time

    SDL_WindowFlags flags = SDL_WINDOW_VULKAN | SDL_WINDOW_HIGH_PIXEL_DENSITY;
    if (desc.resizable) flags |= SDL_WINDOW_RESIZABLE;
    if (desc.hidden || config_get_bool("gfx", "hidden", false)) flags |= SDL_WINDOW_HIDDEN;
    if (!desc.focusable) flags |= SDL_WINDOW_NOT_FOCUSABLE;

    g_window = SDL_CreateWindow(desc.title ? desc.title : "nxrt", desc.width, desc.height, flags);
    if (!g_window) {
        NXLOG_E(kTag, "SDL_CreateWindow failed: %s", SDL_GetError());
        return false;
    }
    keep_window_in_view();
    int pw = 0, ph = 0;
    current_pixel_size(&pw, &ph);
    NXLOG_I(kTag, "window %dx%d, pixels %dx%d, density %.2f%s", desc.width, desc.height, pw, ph,
            static_cast<double>(pixel_density()), (flags & SDL_WINDOW_HIDDEN) ? " (hidden)" : "");
    return true;
}

void destroy_window() {
    if (!g_window) return;
    SDL_DestroyWindow(g_window);
    g_window = nullptr;
}

bool has_window() { return g_window != nullptr; }

void* native_window() { return g_window; }

void* native_hwnd() {
    if (!g_window) return nullptr;
#if defined(_WIN32)
    return SDL_GetPointerProperty(SDL_GetWindowProperties(g_window), SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr);
#else
    // The Metal view: what a CAMetalLayer is attached to. VK_EXT_metal_surface takes it, and it is the macOS answer to
    // "the native window handle" that platform.h promises (a CAMetalLayer wraps the NSView SDL created).
    return SDL_GetPointerProperty(SDL_GetWindowProperties(g_window), SDL_PROP_WINDOW_COCOA_WINDOW_POINTER, nullptr);
#endif
}

void set_window_title(const char* title) {
    if (g_window && title) SDL_SetWindowTitle(g_window, title);
}

void pixel_size(int* w, int* h) { current_pixel_size(w, h); }

int window_modes() {
#if defined(__ANDROID__)
    return kModeBorderless;   // SDL's Android window is the activity's surface: one mode, whatever the settings say
#else
    return kModeWindowed | kModeBorderless | kModeExclusive;
#endif
}

bool portrait() {
#if defined(__ANDROID__)
    static const bool on = [] { const char* v = getenv("NXRT_ANDROID_PORTRAIT"); return v && v[0] == '1'; }();
    return on;
#else
    return false;
#endif
}

bool landscape_only() {
#if defined(__ANDROID__)
    // init() sets SDL_HINT_ORIENTATIONS to the two landscape orientations, or the portrait ones (the app's Portrait screen setting)
    return !portrait();
#else
    return false;
#endif
}

bool surface_replaceable() {
#if defined(__ANDROID__)
    return true;
#else
    return false;
#endif
}

uint64_t surface_generation() {
    void* h = window_surface_handle();
    if (h) {
        void* prev = g_surface_seen.exchange(h);
        if (prev && prev != h) g_surface_gen.fetch_add(1);
    }
    return g_surface_gen.load();
}

bool set_window_size(int w, int h) {
    if (!g_window || !SDL_SetWindowSize(g_window, w, h)) return false;
    keep_window_in_view();
    return true;
}

bool minimized() { return window_flag(SDL_WINDOW_MINIMIZED); }

bool focused() { return window_flag(SDL_WINDOW_INPUT_FOCUS); }

bool visible() { return g_window != nullptr && !window_flag(SDL_WINDOW_HIDDEN); }

// ---- fullscreen ---------------------------------------------------------------------------------------------------

bool set_fullscreen(FullscreenMode mode, int w, int h, float hz) {
    if (!g_window) return false;
    char before[256];
    describe_window(before, sizeof before);
    NXLOG_I(kTag, "set_fullscreen(%s, %dx%d @ %.2f Hz) from %s", mode_name(mode), w, h, static_cast<double>(hz), before);
    bool ok = false;
    switch (mode) {
        case FullscreenMode::Windowed:
            ok = SDL_SetWindowFullscreen(g_window, false);
            break;
        case FullscreenMode::Borderless:
            // A NULL mode means "desktop resolution, borderless".
            ok = SDL_SetWindowFullscreenMode(g_window, nullptr) && SDL_SetWindowFullscreen(g_window, true);
            break;
        case FullscreenMode::Exclusive: {
            const SDL_DisplayID display = SDL_GetDisplayForWindow(g_window);
            SDL_DisplayMode chosen{};
            bool found = false;
            if (w == 0 && h == 0) {
                const SDL_DisplayMode* desktop = SDL_GetDesktopDisplayMode(display);
                if (desktop) {
                    chosen = *desktop;
                    found = true;
                }
            } else {
                found = SDL_GetClosestFullscreenDisplayMode(display, w, h, hz, true, &chosen);
            }
            ok = found && SDL_SetWindowFullscreenMode(g_window, &chosen) && SDL_SetWindowFullscreen(g_window, true);
            break;
        }
    }
    if (!ok) {
        NXLOG_W(kTag, "set_fullscreen(%s) refused: %s", mode_name(mode), SDL_GetError());
        return false;
    }

    // Wait until SDL reports the new state, pumping events meanwhile (SDL applies it through the event loop).
    SDL_SyncWindow(g_window);
    const Uint64 deadline = SDL_GetTicks() + kFullscreenWaitMs;
    while (fullscreen_mode() != mode && SDL_GetTicks() < deadline) pump_events(true, 20);

    const bool reached = fullscreen_mode() == mode;
    if (!reached) NXLOG_W(kTag, "set_fullscreen(%s): SDL did not report the new state within %llu ms",
                          mode_name(mode), static_cast<unsigned long long>(kFullscreenWaitMs));
    // #1212: requested against reached, with the flags and the display, for a window that went black or "exclusive" in borderless
    char after[256];
    describe_window(after, sizeof after);
    NXLOG_I(kTag, "set_fullscreen(%s): %s; now %s", mode_name(mode), reached ? "reached" : "not reached", after);
    return reached;
}

FullscreenMode fullscreen_mode() {
    if (!window_flag(SDL_WINDOW_FULLSCREEN)) return FullscreenMode::Windowed;
    return SDL_GetWindowFullscreenMode(g_window) ? FullscreenMode::Exclusive : FullscreenMode::Borderless;
}

bool describe_window(char* out, int cap) {
    if (!out || cap <= 0) return false;
    if (!g_window) {
        std::snprintf(out, static_cast<size_t>(cap), "no window");
        return false;
    }
    const int number = window_display();
    Rect d, w;
    display_bounds(number, &d);
    window_rect(&w);
    std::snprintf(out, static_cast<size_t>(cap), "window %s, SDL flags 0x%llx, display %d (%d,%d %dx%d), window rect %d,%d %dx%d",
                  mode_name(fullscreen_mode()), static_cast<unsigned long long>(SDL_GetWindowFlags(g_window)), number, d.x, d.y, d.w, d.h,
                  w.x, w.y, w.w, w.h);
    return true;
}

#if defined(__ANDROID__)
namespace {
// SDL's Android back end knows one mode (the rate at start): the app passes the display's allowed modes (GameActivity,
// NXRT_ANDROID_DISPLAY_RATES, comma separated, ";arr" after them on an adaptive refresh display). Parsed again only when the native
// surface changes (start, back from the background): the app sets the variable before it resumes, so it is never read while being written.
std::vector<float> android_rates(bool* arr = nullptr) {
    static std::mutex mu;
    static uint64_t gen = ~uint64_t{0};
    static std::vector<float> rates;
    static bool adaptive = false;
    const uint64_t now = surface_generation();
    std::lock_guard<std::mutex> lk(mu);
    if (now != gen) {
        gen = now;
        rates.clear();
        const char* env = std::getenv("NXRT_ANDROID_DISPLAY_RATES");
        adaptive = env && std::strstr(env, ";arr");
        if (env)
            for (const char* q = env; *q;) {
                char* end = nullptr;
                const float r = std::strtof(q, &end);
                if (end == q) break;
                if (r > 0.f) rates.push_back(r);
                q = *end == ',' ? end + 1 : end;
            }
    }
    if (arr) *arr = adaptive;
    return rates;
}
}  // namespace
#endif

float display_refresh_hz() {
    if (!g_window) return 0.f;
    const SDL_DisplayMode* m = SDL_GetDesktopDisplayMode(SDL_GetDisplayForWindow(g_window));
    float hz = m ? m->refresh_rate : 0.f;
#if defined(__ANDROID__)
    // An adaptive phone panel reports the rate it runs at when the game starts as the desktop mode (60 on a 120 Hz screen); the frame
    // rate vote (set_frame_rate) moves it to the top allowed mode for an uncapped game
    const std::vector<float> rates = display_refresh_rates();
    if (!rates.empty()) hz = rates.back();
#endif
    return hz;
}

float display_current_hz() {
#if defined(__ANDROID__)
    return os::display::refresh_hz();
#else
    if (!g_window) return 0.f;
    const SDL_DisplayMode* m = SDL_GetDesktopDisplayMode(SDL_GetDisplayForWindow(g_window));
    return m ? m->refresh_rate : 0.f;
#endif
}

std::vector<float> display_refresh_rates() {
    std::vector<float> out;
    const auto add = [&out](float r) {
        if (r > 0.f && std::none_of(out.begin(), out.end(), [r](float o) { return std::abs(o - r) < 0.5f; })) out.push_back(r);
    };
#if defined(__ANDROID__)
    for (const float r : android_rates()) add(r);
#endif
    if (out.empty() && g_window) {
        int n = 0;
        if (SDL_DisplayMode** modes = SDL_GetFullscreenDisplayModes(SDL_GetDisplayForWindow(g_window), &n)) {
            for (int i = 0; i < n; ++i) add(modes[i]->refresh_rate);
            SDL_free(modes);
        }
        if (out.empty())   // no mode list: the rate the display runs at
            if (const SDL_DisplayMode* m = SDL_GetDesktopDisplayMode(SDL_GetDisplayForWindow(g_window))) add(m->refresh_rate);
    }
    std::sort(out.begin(), out.end());
    return out;
}

namespace {
std::atomic<float> g_frame_rate{0.f};

// Sends the kept rate to the current native surface (Android); the vote belongs to the surface, so a new one needs it again. Called from
// the play thread (a new cap) and the render thread (a new surface): one at a time, so the last rate kept is the last one sent.
void vote_frame_rate() {
#if defined(__ANDROID__)
    static std::mutex mu;
    std::lock_guard<std::mutex> lk(mu);
    if (auto* aw = static_cast<ANativeWindow*>(window_surface_handle())) {
        ANativeWindow_acquire(aw);   // narrows the race with SDL releasing the surface, as current_pixel_size
        const float fps = g_frame_rate.load();
        const int rc = ANativeWindow_setFrameRate(aw, fps, ANATIVEWINDOW_FRAME_RATE_COMPATIBILITY_FIXED_SOURCE);
        ANativeWindow_release(aw);
        NXLOG_I(kTag, "frame rate vote %g fps%s", static_cast<double>(fps), rc ? " (refused)" : "");
    }
#endif
}
}  // namespace

void set_frame_rate(float fps) {
    if (g_frame_rate.exchange(fps) != fps) vote_frame_rate();
}

bool display_adaptive_refresh() {
#if defined(__ANDROID__)
    bool arr = false;
    android_rates(&arr);
    return arr;
#else
    return false;
#endif
}

float refresh_rate_for(double cap) {
#if defined(__ANDROID__)
    return nxrt::refresh_rate_for(cap, display_refresh_rates(), display_adaptive_refresh());
#else
    (void)cap;
    return display_refresh_hz();
#endif
}

bool window_hdr(WindowHdr* out) {
    if (!g_window || !out) return false;
    const SDL_PropertiesID props = SDL_GetWindowProperties(g_window);
    out->enabled = SDL_GetBooleanProperty(props, SDL_PROP_WINDOW_HDR_ENABLED_BOOLEAN, false);
    out->headroom = SDL_GetFloatProperty(props, SDL_PROP_WINDOW_HDR_HEADROOM_FLOAT, 1.0f);
    return true;
}

// ---- displays -----------------------------------------------------------------------------------------------------

namespace {
// The display ids in the system's order; empty when SDL has none. The caller frees nothing.
std::vector<SDL_DisplayID> display_ids() {
    std::vector<SDL_DisplayID> out;
    int n = 0;
    if (SDL_DisplayID* ids = SDL_GetDisplays(&n)) {
        out.assign(ids, ids + (n > 0 ? n : 0));
        SDL_free(ids);
    }
    return out;
}
}  // namespace

int display_count() { return static_cast<int>(display_ids().size()); }

bool display_name(int number, char* out, int cap) {
    if (!out || cap <= 0) return false;
    out[0] = '\0';
    const std::vector<SDL_DisplayID> ids = display_ids();
    if (number < 1 || number > static_cast<int>(ids.size())) return false;
    const SDL_DisplayID id = ids[static_cast<size_t>(number - 1)];
    const char* name = SDL_GetDisplayName(id);
    const SDL_DisplayMode* m = SDL_GetDesktopDisplayMode(id);
    if (m) std::snprintf(out, static_cast<size_t>(cap), "%d: %s (%dx%d @ %.0f Hz)", number, name && *name ? name : "Display", m->w, m->h, static_cast<double>(m->refresh_rate));
    else std::snprintf(out, static_cast<size_t>(cap), "%d: %s", number, name && *name ? name : "Display");
    return true;
}

int window_display() {
    if (!g_window) return 0;
    const SDL_DisplayID cur = SDL_GetDisplayForWindow(g_window);
    const std::vector<SDL_DisplayID> ids = display_ids();
    for (size_t i = 0; i < ids.size(); ++i)
        if (ids[i] == cur) return static_cast<int>(i) + 1;
    return 0;
}

bool move_to_display(int number) {
    if (!g_window) return false;
    const std::vector<SDL_DisplayID> ids = display_ids();
    if (number < 1 || number > static_cast<int>(ids.size())) return false;
    const SDL_DisplayID id = ids[static_cast<size_t>(number - 1)];
    if (SDL_GetDisplayForWindow(g_window) == id) return true;
    const FullscreenMode mode = fullscreen_mode();
    if (mode != FullscreenMode::Windowed && !set_fullscreen(FullscreenMode::Windowed)) return false;
    const bool ok = SDL_SetWindowPosition(g_window, SDL_WINDOWPOS_CENTERED_DISPLAY(id), SDL_WINDOWPOS_CENTERED_DISPLAY(id));
    if (!ok) NXLOG_W(kTag, "move_to_display(%d) failed: %s", number, SDL_GetError());
    keep_window_in_view();
    if (mode != FullscreenMode::Windowed) set_fullscreen(mode);
    return ok;
}

// ---- relative mouse -----------------------------------------------------------------------------------------------

bool set_relative_mouse(bool on) {
    if (!g_window) return false;
    if (!SDL_SetWindowRelativeMouseMode(g_window, on)) {
        NXLOG_W(kTag, "set_relative_mouse(%d) failed: %s", on ? 1 : 0, SDL_GetError());
        return false;
    }
    return true;
}

bool relative_mouse() { return g_window != nullptr && SDL_GetWindowRelativeMouseMode(g_window); }

// The OS cursor of the window (menus draw it; relative mode hides it by itself). Cheap when nothing changes.
void set_cursor_visible(bool on) {
    if (!g_window) return;
    if (on == SDL_CursorVisible()) return;
    if (on) SDL_ShowCursor();
    else SDL_HideCursor();
}

void set_text_input(bool on) {
    if (!g_window || SDL_TextInputActive(g_window) == on) return;
    if (!(on ? SDL_StartTextInput(g_window) : SDL_StopTextInput(g_window))) NXLOG_W(kTag, "set_text_input(%d) failed: %s", on ? 1 : 0, SDL_GetError());
}

bool screen_keyboard_shown() { return g_window && SDL_HasScreenKeyboardSupport() && SDL_ScreenKeyboardShown(g_window); }

bool relative_mouse_is_raw() {
    const char* v = SDL_GetHint(SDL_HINT_MOUSE_RELATIVE_SYSTEM_SCALE);
    return v == nullptr || std::strcmp(v, "0") == 0;
}

// ---- events -------------------------------------------------------------------------------------------------------

int pump_events(bool wait, int timeout_ms) {
    if (!g_inited) return 0;
#ifdef _WIN32
    pad_rescan(SDL_GetTicksNS());
#endif
    SDL_Event ev;
    int handled = 0;
    bool have = false;
    if (wait) {
        have = timeout_ms < 0 ? SDL_WaitEvent(&ev) : SDL_WaitEventTimeout(&ev, timeout_ms);
    } else {
        have = SDL_PollEvent(&ev);
    }
    while (have) {
        ++handled;
        translate(ev);
        have = SDL_PollEvent(&ev);
    }
    return handled;
}

bool quit_requested() { return g_quit; }

void clear_quit() { g_quit = false; }

void request_quit() { g_quit = true; }

uint64_t ticks_ns() { return SDL_GetTicksNS(); }

// ---- gamepad polling, sensors and rumble ------------------------------------------------------------------------------

bool gamepad_poll(uint32_t id, GamepadRaw* out) {
    SDL_Gamepad* pad = find_pad(id);
    if (!pad || !out) return false;
    static_assert(SDL_GAMEPAD_AXIS_COUNT == 6, "GamepadRaw::axes holds the six SDL axes");
    GamepadRaw s;
    for (int n = 0; n < SDL_GAMEPAD_BUTTON_COUNT && n < 32; ++n) {
        if (SDL_GetGamepadButton(pad, static_cast<SDL_GamepadButton>(n))) s.buttons |= uint32_t{1} << n;
    }
    for (int i = 0; i < SDL_GAMEPAD_AXIS_COUNT; ++i) {
        s.axes[i] = SDL_GetGamepadAxis(pad, static_cast<SDL_GamepadAxis>(i));
    }
    read_face_labels(pad, s.face_label);
    *out = s;
    return true;
}

bool gamepad_sensors(uint32_t id, float accel[3], float gyro[3]) {
    const OpenPad* op = find_open(id);
    if (!op || !accel || !gyro) return false;
    SDL_Gamepad* pad = op->pad;
    if (!has_motion(pad) && op->motion_from) {   // a Steam virtual pad: the hidden pad behind it (update_parking)
        if (const OpenPad* h = find_open(op->motion_from)) pad = h->pad;
    }
    const bool present = SDL_GamepadHasSensor(pad, SDL_SENSOR_ACCEL) && SDL_GamepadSensorEnabled(pad, SDL_SENSOR_ACCEL) &&
                         SDL_GamepadHasSensor(pad, SDL_SENSOR_GYRO) && SDL_GamepadSensorEnabled(pad, SDL_SENSOR_GYRO);
    if (!present) return false;
    return SDL_GetGamepadSensorData(pad, SDL_SENSOR_ACCEL, accel, 3) &&
           SDL_GetGamepadSensorData(pad, SDL_SENSOR_GYRO, gyro, 3);
}

bool gamepad_rumble(uint32_t id, uint16_t low, uint16_t high, uint32_t duration_ms) {
    SDL_Gamepad* pad = find_pad(id);
    if (!pad) return false;
    return SDL_RumbleGamepad(pad, low, high, duration_ms);
}

// ---- the device's own vibrator ----------------------------------------------------------------------------------------

#if defined(__ANDROID__)
namespace {
// SDL's Android haptic back end lists the phone's vibrator as the haptic device "VIBRATOR_SERVICE" (SDLControllerManager.java,
// SDLHapticHandler; the app holds the VIBRATE permission). A rumble on it is a JNI call into Vibrator.vibrate, a binder call: it
// runs on a thread of its own so the frame never waits for it. The device is opened on the caller's thread at the first request
// (a lookup in SDL's list, no JNI); the thread only plays.
struct Vibrator {
    std::mutex m;
    std::condition_variable cv;
    SDL_Haptic* haptic = nullptr;
    bool opened = false;      // the lookup ran (haptic may still be null: no vibrator)
    uint32_t ms = 0;          // the request waiting for the thread, 0 = none
    float level = 0;
};
Vibrator g_vib;

// SDL's haptic subsystem is started here, at the first request: its Android back end lists the vibrator when it starts, and a
// player who never asks for a vibration never starts it.
SDL_Haptic* open_vibrator() {
    if (!SDL_InitSubSystem(SDL_INIT_HAPTIC)) {
        NXLOG_W(kTag, "haptic init failed: %s", SDL_GetError());
        return nullptr;
    }
    SDL_Haptic* h = nullptr;
    int n = 0;
    if (SDL_HapticID* ids = SDL_GetHaptics(&n)) {
        for (int i = 0; i < n && !h; ++i)
            if (const char* name = SDL_GetHapticNameForID(ids[i]); name && std::strcmp(name, "VIBRATOR_SERVICE") == 0) h = SDL_OpenHaptic(ids[i]);
        SDL_free(ids);
    }
    if (h && !SDL_InitHapticRumble(h)) {
        SDL_CloseHaptic(h);
        h = nullptr;
    }
    NXLOG_I(kTag, "vibrator: %s", h ? "VIBRATOR_SERVICE" : "none (haptics do nothing)");
    return h;
}

void vibrator_thread(SDL_Haptic* h) {
    for (;;) {
        std::unique_lock<std::mutex> lk(g_vib.m);
        g_vib.cv.wait(lk, [] { return g_vib.ms != 0; });
        const uint32_t ms = g_vib.ms;
        const float level = g_vib.level;
        g_vib.ms = 0;
        lk.unlock();
        SDL_PlayHapticRumble(h, level, ms);
    }
}
}  // namespace
#endif

void haptic(int strength, float scale) {
    constexpr uint32_t kMs[2] = {12, 25};      // strength 1, 2
    constexpr float kLevel[2] = {0.5f, 0.8f};  // amplitude 0..1 (SDL's Android back end: VibrationEffect amplitude * 255)
    const int k = std::clamp(strength, 1, 2) - 1;
    const float level = std::clamp(kLevel[k] * (scale > 0.f ? scale : 1.f), 0.1f, 1.f);
    NXLOG_D(kTag, "haptic %d (%u ms, level %.2f)", k + 1, static_cast<unsigned>(kMs[k]), static_cast<double>(level));
#if defined(__ANDROID__)
    std::lock_guard<std::mutex> lk(g_vib.m);
    if (!g_vib.opened) {
        g_vib.opened = true;
        g_vib.haptic = open_vibrator();
        if (g_vib.haptic) std::thread(vibrator_thread, g_vib.haptic).detach();
    }
    if (!g_vib.haptic) return;
    g_vib.ms = kMs[k];   // a request not played yet is replaced: only the latest press is felt
    g_vib.level = level;
    g_vib.cv.notify_one();
#endif
}

bool direct_touch_present() {
#if defined(__ANDROID__)
    // Every Android device the app runs on has a touch screen, and SDL's list can be empty until the first touch (Android_OnTouch adds
    // the device then, SDL_androidtouch.c): read at start, a phone would count as having none and its first finger be dropped.
    return true;
#else
    if (!g_inited) return false;
    int n = 0;
    SDL_TouchID* ids = SDL_GetTouchDevices(&n);
    bool found = false;
    for (int i = 0; i < n && !found; ++i) found = screen_touch(ids[i], SDL_GetTouchDeviceType(ids[i]));
    SDL_free(ids);
    return found;
#endif
}

// ---- Vulkan -------------------------------------------------------------------------------------------------------

const char* const* vulkan_instance_extensions(uint32_t* count) {
    if (count) *count = 0;
    if (!SDL_Vulkan_LoadLibrary(nullptr)) {
        NXLOG_E(kTag, "SDL_Vulkan_LoadLibrary failed: %s", SDL_GetError());
        return nullptr;
    }
    Uint32 n = 0;
    const char* const* list = SDL_Vulkan_GetInstanceExtensions(&n);
    if (count) *count = n;
    return list;
}

bool create_vulkan_surface(void* vk_instance, uint64_t* surface_out) {
    if (!g_window || !vk_instance || !surface_out) return false;
#if defined(__ANDROID__)
    // A player-installed driver runs behind a private copy of the loader that SDL never opened (src/os/os_android_vkdriver.cpp):
    // SDL would resolve vkCreateAndroidSurfaceKHR through the system loader, which cannot take this instance.
    vote_frame_rate();   // a new native surface (start, back from the background) has no vote yet
    if (os::custom_vulkan_gipa()) return os::custom_vulkan_create_surface(vk_instance, window_surface_handle(), surface_out);
#endif
    VkSurfaceKHR surface = nullptr;
    if (!SDL_Vulkan_CreateSurface(g_window, static_cast<VkInstance>(vk_instance), nullptr, &surface)) {
        NXLOG_E(kTag, "SDL_Vulkan_CreateSurface failed: %s", SDL_GetError());
        return false;
    }
    *surface_out = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(surface));
    return true;
}

void destroy_vulkan_surface(void* vk_instance, uint64_t surface) {
    if (!vk_instance || !surface) return;
#if defined(__ANDROID__)
    if (os::custom_vulkan_gipa()) return os::custom_vulkan_destroy_surface(vk_instance, surface);
#endif
    SDL_Vulkan_DestroySurface(static_cast<VkInstance>(vk_instance),
                              reinterpret_cast<VkSurfaceKHR>(static_cast<uintptr_t>(surface)), nullptr);
}

}  // namespace nxrt::platform
