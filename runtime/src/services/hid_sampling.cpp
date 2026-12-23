// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
// The sampling half of the hid service: the shared memory block, and one InputSnapshot turned into one new entry in every active ring.
// Values and layout: Switchbrew "HID services" (shared memory) and libnx hid.h; the block's constants are in hid_shm.h.
//
// The game reads the block on any core without a lock, so a change of a pad's style is written back to front: first what describes the pad,
// then its rings, and the style word last, with release order. Whoever sees the new style sees a pad that is already complete.
#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstring>
#include <initializer_list>
#include <iterator>
#include <memory>
#include <mutex>
#include <tuple>

#include "hid_internal.h"
#include "nxrt/memory.h"

namespace nxrt::services {

using namespace hidsvc;

namespace {

// One pad's entry in the block.
enum ButtonRing : uint32_t { kRingFull, kRingHandheld, kRingPair, kRingLeft, kRingRight, kRingPalma, kRingSystemExt, kButtonRings };
enum MotionRing : uint32_t { kMotionFull, kMotionHandheld, kMotionPairLeft, kMotionPairRight, kMotionLeft, kMotionRight, kMotionRings };

struct ShellColor {
    uint32_t body, buttons;
};
struct PadBlock {
    uint32_t style;
    uint32_t assignment;
    uint32_t full_color_attribute;
    ShellColor full_color;
    uint32_t joy_color_attribute;
    ShellColor joy_color[2];   // left, right
    Ring<NpadCommonState> buttons[kButtonRings];
    Ring<SixAxisState> motion[kMotionRings];
    uint32_t device_type;
    uint32_t reserved;
    uint64_t properties;
    uint32_t button_properties;
    uint32_t battery[3];       // pair or full pad, left, right
    uint8_t rest[kNpadEntrySize - kFooterUiAttribute];
};
static_assert(sizeof(PadBlock) == kNpadEntrySize);
static_assert(offsetof(PadBlock, assignment) == kJoyAssignmentMode);
static_assert(offsetof(PadBlock, full_color_attribute) == kFullKeyColor);
static_assert(offsetof(PadBlock, joy_color_attribute) == kJoyColor);
static_assert(offsetof(PadBlock, buttons) == kFullKeyLifo);
static_assert(offsetof(PadBlock, buttons) + kRingSystemExt * sizeof(Ring<NpadCommonState>) == kSystemExtLifo);
static_assert(offsetof(PadBlock, motion) == kFullKeySixAxisLifo);
static_assert(offsetof(PadBlock, motion) + kMotionRight * sizeof(Ring<SixAxisState>) == kJoyRightSixAxisLifo);
static_assert(offsetof(PadBlock, device_type) == kDeviceType);
static_assert(offsetof(PadBlock, properties) == kSystemProperties);
static_assert(offsetof(PadBlock, battery) == kBatteryJoyDual);

PadBlock& pad_block(uint8_t* host, uint32_t entry) {
    return *reinterpret_cast<PadBlock*>(host + kNpads + entry * kNpadEntrySize);
}

// What the game is told about a pad of each style.
struct StyleFacts {
    uint32_t tag;
    ButtonRing ring;
    uint32_t motion_rings;    // bit n = MotionRing n
    uint32_t device_type;
    uint64_t properties;
    uint32_t attributes;
    uint32_t assignment;      // 0 dual, 1 single
};

constexpr uint32_t bits(std::initializer_list<uint32_t> list) {
    uint32_t mask = 0;
    for (const uint32_t b : list) mask |= 1u << b;
    return mask;
}

// NpadSystemProperties: 3 to 5 are set for every pad; 11 ABXY layout, 12 SL/SR layout, 13 has plus, 14 has minus.
constexpr uint32_t kBothHalves = bits({3, 4, 5, 11, 13, 14});

// In the order of NpadStyle, without None.
constexpr StyleFacts kStyles[] = {
    {kTagFullKey, kRingFull, bits({kMotionFull}), bits({0}), kBothHalves, kAttrConnected | kAttrWired, 0},
    {kTagHandheld, kRingHandheld, bits({kMotionHandheld}), bits({2, 3}), kBothHalves, kAttrConnected | kAttrWired, 0},
    {kTagJoyDual, kRingPair, bits({kMotionPairLeft, kMotionPairRight}), bits({4, 5}), kBothHalves,
     kAttrConnected | kAttrLeftConnected | kAttrRightConnected, 0},
    {kTagJoyLeft, kRingLeft, bits({kMotionLeft}), bits({4}), bits({3, 4, 5, 12, 14}), kAttrConnected | kAttrLeftConnected, 1},
    {kTagJoyRight, kRingRight, bits({kMotionRight}), bits({5}), bits({3, 4, 5, 12, 13}), kAttrConnected | kAttrRightConnected, 1},
};
static_assert(std::size(kStyles) == static_cast<size_t>(NpadStyle::JoyRight));

constexpr uint32_t kBatteryFull = 4;
constexpr uint32_t kMotionConnected = 1u << 0;
constexpr uint32_t kMouseConnected = 1u << 1;

// The facts of the style an entry shows, or null while it shows no pad. Caller holds st().mu.
const StyleFacts* shown_style(const HidState& s, uint32_t entry, const NpadInput& in, bool docked) {
    const uint32_t row = static_cast<uint32_t>(in.style) - 1;   // None wraps around to a row past the end
    if (!in.connected || row >= std::size(kStyles)) return nullptr;
    if (!(s.supported_index_mask >> entry & 1) || (docked && entry == kEntryHandheld)) return nullptr;
    return kStyles[row].tag & s.supported_styles ? &kStyles[row] : nullptr;
}

// The four direction bits of a stick follow each other: left, up, right, down.
uint64_t stick_directions(const StickValue& v, nxrt::hid::NpadButtonBit left) {
    const uint64_t dirs = uint64_t{v.x < -kStickButtonThreshold} | uint64_t{v.y > kStickButtonThreshold} << 1 |
                          uint64_t{v.x > kStickButtonThreshold} << 2 | uint64_t{v.y < -kStickButtonThreshold} << 3;
    return dirs << left;
}

NpadCommonState button_state(const NpadInput& in, uint32_t attributes) {
    NpadCommonState v{};
    v.buttons = in.buttons | stick_directions(in.left, nxrt::hid::kBtnStickLLeft) | stick_directions(in.right, nxrt::hid::kBtnStickRLeft);
    v.lx = in.left.x;
    v.ly = in.left.y;
    v.rx = in.right.x;
    v.ry = in.right.y;
    v.attributes = attributes;
    return v;
}

SixAxisState motion_state(const nxrt::hid::SixAxisSample& in) {
    SixAxisState v{};
    v.delta_time = kSampleNs;
    std::copy_n(in.accel, 3, v.accel);
    std::copy_n(in.gyro, 3, v.gyro);
    std::copy_n(in.angle, 3, v.angle);
    std::copy_n(in.direction, 9, v.direction);
    v.attributes = kMotionConnected;
    return v;
}

// The fields beside the rings. A pad that goes away keeps its colours, batteries and assignment.
void describe_pad(PadBlock& pad, const StyleFacts* style, const NpadInput& in) {
    pad.device_type = style ? style->device_type : 0;
    pad.properties = style ? style->properties : 0;
    if (!style) return;
    const ShellColor color{in.color_body, in.color_buttons};
    pad.assignment = style->assignment;
    pad.full_color_attribute = pad.joy_color_attribute = 0;
    pad.full_color = pad.joy_color[0] = pad.joy_color[1] = color;
    std::fill(std::begin(pad.battery), std::end(pad.battery), kBatteryFull);
}

// One new entry in each ring of a kind: the state where the ring's bit is set in `live`, an empty one elsewhere.
template <class State, size_t N>
void push_all(Ring<State> (&rings)[N], uint32_t live, const State& state) {
    for (size_t r = 0; r < N; ++r) ring_push(&rings[r], live >> r & 1 ? state : State{});
}

// Every ring of the entry gets an entry, also those of a pad that is not there: a reader expects all counters to keep running.
// Caller holds st().mu.
void sample_npad(HidState& s, uint8_t* host, uint32_t entry, const InputSnapshot& snap, bool docked) {
    const NpadInput& in = snap.npad[slot_of_entry(entry)];
    const StyleFacts* style = shown_style(s, entry, in, docked);
    const uint32_t tag = style ? style->tag : 0;
    const bool changed = tag != s.last_tag[entry];
    PadBlock& pad = pad_block(host, entry);
    if (changed) describe_pad(pad, style, in);

    if (style) {
        push_all(pad.buttons, bits({style->ring, kRingSystemExt}), button_state(in, style->attributes));
        push_all(pad.motion, style->motion_rings, motion_state(in.six_axis));
    } else {
        push_all(pad.buttons, 0, {});
        push_all(pad.motion, 0, {});
    }

    if (!changed) return;
    std::atomic_ref<uint32_t>(pad.style).store(tag, std::memory_order_release);
    s.last_tag[entry] = tag;
    s.connected[entry] = tag != 0;
    s.style_event[entry].signal();
}

// ---- the devices with a single ring: where it is, what turns it on, and what of the snapshot goes into an empty state.
template <class State>
struct Device {
    uint64_t offset;
    bool HidState::*active;
    void (*fill)(State&, const InputSnapshot&);
};

void fill_touch(TouchScreenState& v, const InputSnapshot& snap) {
    v.count = static_cast<int32_t>(std::min<uint32_t>(snap.touch.count, std::size(v.touches)));
    std::transform(snap.touch.fingers, snap.touch.fingers + v.count, v.touches, [](const nxrt::hid::TouchFinger& f) {
        return TouchState{.finger = f.id, .x = f.x, .y = f.y, .diameter_x = f.diameter_x, .diameter_y = f.diameter_y,
                          .rotation_angle = static_cast<uint32_t>(f.angle)};
    });
}

void fill_mouse(MouseState& v, const InputSnapshot& snap) {
    const auto& [x, y, dx, dy, wheel_dx, wheel_dy, buttons, connected] = snap.mouse;
    v = {0, x, y, dx, dy, wheel_dx, wheel_dy, buttons, connected ? kMouseConnected : 0};
}

void fill_keyboard(KeyboardState& v, const InputSnapshot& snap) {
    v.modifiers = snap.keyboard.modifiers;
    std::copy_n(snap.keyboard.keys, std::size(v.keys), v.keys);
}

constexpr std::tuple kDevices{
    Device<DebugPadState>{kDebugPad, &HidState::debug_pad_active, [](DebugPadState&, const InputSnapshot&) {}},   // never plugged in
    Device<TouchScreenState>{kTouchScreen, &HidState::touch_active, fill_touch},
    Device<MouseState>{kMouse, &HidState::mouse_active, fill_mouse},
    Device<KeyboardState>{kKeyboard, &HidState::keyboard_active, fill_keyboard},
};

template <class Visit>
void each_device(Visit visit) {
    std::apply([&](const auto&... device) { (visit(device), ...); }, kDevices);
}

}  // namespace

namespace hidsvc {

void init_shm(uint8_t* host) {
    std::memset(host, 0, kSize);
    each_device([host]<class State>(const Device<State>& d) { ring_init<State>(host, d.offset); });
    const auto open = [](auto& rings) {
        for (auto& ring : rings) ring.buffer_count = kRingEntries;
    };
    for (uint32_t entry = 0; entry < kNpadCount; ++entry) {
        open(pad_block(host, entry).buttons);
        open(pad_block(host, entry).motion);
    }
    // Switchbrew only names this field; these are the values games accept. The first word stays 0.
    for (uint32_t word = 1; word < 4; ++word) w32(host, kNpadCondition + word * 4, 1);
}

// Creates the shared memory on first use, and again when the kernel region it lived in is gone (tests re-initialise the runtime).
// Caller holds st().mu.
bool shm_ready(HidState& s) {
    if (s.shm && s.shm->ok() && mem::is_mapped(s.shm->host(), kSize)) return true;
    s.shm.emplace(kSize, "hid");
    if (!s.shm->ok()) {
        s.shm.reset();
        return false;
    }
    init_shm(reinterpret_cast<uint8_t*>(s.shm->host()));
    std::fill(std::begin(s.last_tag), std::end(s.last_tag), 0u);   // the new block shows no pad yet
    return true;
}

// Always through host(): it moves to the guest's view once the guest maps the object. Caller holds st().mu.
uint8_t* host_of(HidState& s) {
    if (!shm_ready(s)) return nullptr;
    return reinterpret_cast<uint8_t*>(s.shm->host());
}

// The input for one sample: the source's, or the default pads (player 1 idle FullKey, handheld in handheld mode), through the input filter.
InputSnapshot read_input() {
    InputSnapshot snap;
    const std::shared_ptr<nxrt::hid::InputSource> src = nxrt::hid::input_source();
    if (src) {
        src->poll(snap);
    } else {
        snap.npad[0].connected = true;
        snap.npad[0].style = NpadStyle::FullKey;
        if (!profile().docked) {
            snap.npad[nxrt::hid::kNpadSlotHandheld].connected = true;
            snap.npad[nxrt::hid::kNpadSlotHandheld].style = NpadStyle::Handheld;
        }
    }
    input_filter_apply(snap);
    uint64_t b = 0;
    for (const auto& n : snap.npad)
        if (n.connected) b |= n.buttons;
    nxrt::hid::set_sampled_buttons(b);
    return snap;
}

}  // namespace hidsvc

void hid_sample_once() {
    HidState& s = st();
    InputSnapshot snap = read_input();
    snap.npad[0].buttons |= jc2_pad_buttons();
    const bool docked = profile().docked;
    std::lock_guard<std::mutex> lk(s.mu);
    uint8_t* host = host_of(s);
    if (!host) return;
    if (s.npad_active) {
        for (uint32_t i = 0; i < kNpadCount; ++i) sample_npad(s, host, i, snap, docked);
    }
    each_device([&]<class State>(const Device<State>& d) {
        if (!(s.*d.active)) return;
        State v{};
        d.fill(v, snap);
        ring_push(ring_at<State>(host, d.offset), v);
    });
    sample_nmouse(s);
}

}  // namespace nxrt::services
