// SPDX-License-Identifier: GPL-3.0-or-later
// Clean-room terminal client raw input & camera ray reader (pkp_terminal_input.h).
#include "world/terminal/pkp_terminal_input.h"

#include <cmath>
#include <cstring>
#include <mutex>

#include "core/pkp_guest.h"
#include "core/pkp_layout.h"
#include "nxrt/log.h"
#include "ui/pkp_screens.h"
#include "world/shared/pkp_world_anim.h"
#include "world/shared/pkp_world_players.h"
#include "world/terminal/pkp_terminal_talk.h"

namespace nxrt::games::pkp::world::terminal::input {
namespace {

namespace L = layout;
using proto::kTag;

// Input manager ([main + L::kInputMgr]) per-pad button bytes at +1704 + code:
// 0 left, 1 right, 2 up, 3 down, 4 Y, 5 A, 6 X, 7 B, 8 minus, 9 plus, 10 L, 11 R, 12 ZL, 13 ZR.
constexpr uint64_t kPadBytesOff = 1704;
constexpr uint64_t kRenderViewMgr = M(0x36e3c98);
constexpr uint64_t kRenderViewBase = 0x49b0;
constexpr uint64_t kViewEye = 0x10;
constexpr uint64_t kViewLookAt = 0x20;

struct State {
    uint64_t base = 0;
    uint32_t seq = 0;
    uint8_t bar_slot = 0;
    uint16_t prev_mask = 0;
    std::mutex mu;
    bool have_ray = false;
    float ray_origin[3] = {};
    float ray_dir[3] = {0, 0, 1};
    std::vector<proto::RawInput> out;
    std::vector<proto::Intent> intents_out;
};

State& st() {
    static State s;
    return s;
}

uint16_t read_pad_mask(uint64_t base) {
    const uint64_t mgr = guest::deref(base + L::kInputMgr);
    if (!mgr || !guest::ok(mgr + kPadBytesOff, 16)) return 0;
    uint16_t mask = 0;
    for (int i = 0; i < 16; ++i) {
        if (guest::rd<uint8_t>(mgr + kPadBytesOff + static_cast<uint64_t>(i)) != 0)
            mask |= static_cast<uint16_t>(1u << i);
    }
    return mask;
}

void update_ray(uint64_t base) {
    const uint64_t vmgr = guest::deref(base + kRenderViewMgr);
    if (!vmgr || !guest::ok(vmgr + kRenderViewBase, 8)) return;
    const uint64_t view = guest::rd<uint64_t>(vmgr + kRenderViewBase);
    if (!view || !guest::ok(view + kViewLookAt, 16)) return;
    float eye[3], look[3];
    for (int i = 0; i < 3; ++i) {
        eye[i] = guest::rd<float>(view + kViewEye + static_cast<uint64_t>(i) * 4);
        look[i] = guest::rd<float>(view + kViewLookAt + static_cast<uint64_t>(i) * 4);
    }
    float dx = look[0] - eye[0], dy = look[1] - eye[1], dz = look[2] - eye[2];
    const float len = std::sqrt(dx * dx + dy * dy + dz * dz);
    if (len < 1e-4f) return;
    dx /= len; dy /= len; dz /= len;
    State& s = st();
    std::lock_guard<std::mutex> lk(s.mu);
    std::memcpy(s.ray_origin, eye, sizeof eye);
    s.ray_dir[0] = dx; s.ray_dir[1] = dy; s.ray_dir[2] = dz;
    s.have_ray = true;
}

void queue_raw(proto::RawButton button, uint16_t arg = 0) {
    State& s = st();
    proto::RawInput ri;
    ri.seq = ++s.seq;
    ri.button = button;
    ri.bar_slot = s.bar_slot;
    ri.arg = arg;
    std::lock_guard<std::mutex> lk(s.mu);
    if (s.have_ray) {
        std::memcpy(ri.ray_origin, s.ray_origin, sizeof ri.ray_origin);
        std::memcpy(ri.ray_dir, s.ray_dir, sizeof ri.ray_dir);
    }
    s.out.push_back(ri);
}

}  // namespace

void start(uint64_t base) {
    State& s = st();
    s.base = base;
    s.seq = 0;
    s.bar_slot = 0;
    s.prev_mask = 0;
    std::lock_guard<std::mutex> lk(s.mu);
    s.have_ray = false;
    s.out.clear();
}

void stop() {
    State& s = st();
    s.base = 0;
    std::lock_guard<std::mutex> lk(s.mu);
    s.have_ray = false;
    s.out.clear();
}

void game_frame(::Ctx* c, bool stage_up) {
    State& s = st();
    if (!s.base || !stage_up) {
        s.prev_mask = 0;
        return;
    }
    update_ray(s.base);
    // Sync bar_slot from R + kSelectedSlot when the game's cursor changes (covers both bag 0..119 and handy bar 120..129).
    static uint16_t last_r_slot = 0xffff;
    if (const uint64_t root = guest::deref(s.base + L::kSaveRoot); root && guest::ok(root + L::kSelectedSlot, 2)) {
        const uint16_t cur = guest::rd<uint16_t>(root + L::kSelectedSlot);
        if (cur != last_r_slot) {
            last_r_slot = cur;
            s.bar_slot = cur < proto::kBagSlots ? static_cast<uint8_t>(cur) : static_cast<uint8_t>(0xff);
        }
    }
    const uint16_t mask = read_pad_mask(s.base);
    const uint16_t rising = static_cast<uint16_t>(mask & ~s.prev_mask);
    s.prev_mask = mask;
    if (!rising) return;

    // While a native 0xa9 / 0x27 talk window or native game screen (e.g. 0x8d Bag) is up,
    // let the game's UI InputMgr handle A/B/Y/D-pad natively without sending gameplay RawInput.
    if (talk::open() || screens::menu_up(s.base)) return;

    if (rising & (1u << 2)) queue_raw(proto::RawButton::DPadUp);              // D-Pad Up: follow call
    if (rising & (1u << 3)) queue_raw(proto::RawButton::DPadDown);           // D-Pad Down: drop held item
    // A (interact/PC/chest/workbench/door/bed/talk/pickup), B (jump/cancel), X (Bag), Y (use/place),
    // ZR/ZL (abilities), D-Pad L/R (ability wheel), L/R (hotbar), and + (Main Menu) all run through
    // Pokopia's native player controller; world/R-mutating leaves are intercepted in pkp_terminal_wall.cpp
    // and routed authoritatively to recompia-server.
}

void notify_bar_slot(uint16_t bag_slot) {
    State& s = st();
    s.bar_slot = bag_slot < proto::kBagSlots ? static_cast<uint8_t>(bag_slot) : static_cast<uint8_t>(0xff);
    queue_raw(proto::RawButton::HotbarSlot, bag_slot);
}

void notify_ability(uint8_t ability) {
    queue_raw(proto::RawButton::AbilityNext, ability);
}

void queue_button(proto::RawButton button, uint16_t arg) {
    queue_raw(button, arg);
}

void queue_drop(uint8_t bar_slot, uint8_t count) {
    State& s = st();
    proto::RawInput ri;
    ri.seq = ++s.seq;
    ri.button = proto::RawButton::DPadDown;
    ri.bar_slot = bar_slot;
    ri.arg = count > 0 ? count : 1;
    std::lock_guard<std::mutex> lk(s.mu);
    if (s.have_ray) {
        std::memcpy(ri.ray_origin, s.ray_origin, sizeof ri.ray_origin);
        std::memcpy(ri.ray_dir, s.ray_dir, sizeof ri.ray_dir);
    }
    s.out.push_back(ri);
}

bool camera_ray(float origin[3], float dir[3]) {
    State& s = st();
    std::lock_guard<std::mutex> lk(s.mu);
    if (!s.have_ray) return false;
    std::memcpy(origin, s.ray_origin, sizeof s.ray_origin);
    std::memcpy(dir, s.ray_dir, sizeof s.ray_dir);
    return true;
}

void queue_intent(const proto::Intent& in) {
    State& s = st();
    proto::Intent copy = in;
    copy.seq = ++s.seq;
    std::lock_guard<std::mutex> lk(s.mu);
    s.intents_out.push_back(std::move(copy));
}

std::vector<proto::RawInput> take_inputs() {
    State& s = st();
    std::lock_guard<std::mutex> lk(s.mu);
    std::vector<proto::RawInput> r;
    r.swap(s.out);
    return r;
}

std::vector<proto::Intent> take_intents() {
    State& s = st();
    std::lock_guard<std::mutex> lk(s.mu);
    std::vector<proto::Intent> r;
    r.swap(s.intents_out);
    return r;
}

}  // namespace nxrt::games::pkp::world::terminal::input
