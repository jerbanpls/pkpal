// SPDX-License-Identifier: GPL-3.0-or-later
// Game layer, play mode: the mouse turns the cameras that read the right stick in an update of their own: the photo camera, the room
// camera (houses and rooms) and the two look-around cameras (pkp_play.h; part of play mode's PC features). The photo camera's offsets in
// this text are those of `main` of the 2.0.1 update, the others' of 3.0.0.
//
// The camera manager updates its active camera only (byte +0xd08 + player: 0 follow, 3 photo, 4 room, 5 and 6 look-around), so with one of
// these up the mouse camera hooks (pkp_mouse_camera.cpp) never run, and the hooks here are what tells play mode the game is in play.
//
// Photo mode (the Camera from the main menu or the tool wheel: 0x259bc0 sets the player's flow state 7) switches the camera manager
// (0x3561948) to mode 3: byte +0xcc8 + player = 3, the camera at +0x730 + player * 0xf0 (class vtable 0x322ce40, update 0x8e660). The
// follow camera's update (0x87840) does not run then, so the mouse camera hooks (pkp_mouse_camera.cpp) never tell play mode the game is
// in play: the frame was a menu frame (no capture, the menu pointer, the counts dropped). While the photo camera takes look input its
// update calls the turn function 0x8ee4c (from 0x8eaf0, state +0xe0 = 0): it reads the right stick (pad state + player * 0x120 + 0x278 /
// +0x27c), ignores |x| <= 0.25 (the same for y), and turns by stick * the follow camera's rate (+0xd0 yaw, +0xcc pitch, radians per
// second) * the frame time (s8): yaw +0x84 -= x (sub-mode +0x94 = 2 also +0xc4, clamped), pitch +0x80 += y (negated in sub-modes 1 and 2),
// clamped to the photo tuning limits; +9 / +10 are the game's invert options.
// The mid hooks right after the two stick loads are this module's signal and its way in: the x hook reports the input tick (play mode then
// captures the mouse and hands over the counts, as for the follow camera), and both add the mouse turn to the stick value the game reads,
// so the game's own sub-modes, clamps and character turn apply. The turn is exact radians per count from [mouse] yaw / pitch (the stick
// value is the turn divided by rate * frame time), with the player's [mouse] invert and the game's invert options cancelled, like the
// follow camera's mouse turn. A turn below the game's dead zone waits until it adds up to one past it (at most 0.25 * rate * frame time,
// well under a degree), and a turn past kMaxStick waits for the next frame, so nothing the hand did is lost; a wait older than the grace
// time is dropped (photo mode left and entered again).
// The game's turn is linear in the stick value, so a look sensitivity above 1 (GameHost::look_over) is a factor on what it reads here.
//
// The room camera (turn function 0x9a978, run while its state +0xb8 is 2) has the same dead zone, player index and invert options, but its
// own rates (+0xb0 yaw, +0xac pitch) and limits. It starts each turn slowly: a factor (s10 yaw, s9 pitch) grows from 0 while the stick is
// held. A mouse turn is over before that, so the factor is 1 on a frame with mouse turn in it. Its slow-down toward the room's limits stays.
// It reads the stick whatever is over the world, so a frame counts as play only with no screen up and no event running for its player:
// menus, talks and scenes in a house keep the pointer.
// The look-around cameras (0x9c980, 0x9e0f4) turn at the follow camera's rates like the photo camera. The game ends them itself when an
// event starts.
#include "input/pkp_play_internal.h"
#include "ui/pkp_screens.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

#include "nxrt/jc2_mouse.h"
#include "nxrt/log.h"
#include "nxrt/memory.h"

namespace nxrt::games::pkp::play_detail {

std::atomic<uint64_t> g_photo_ns{0};   // the last photo-camera turn (play_photo_live)

namespace {

constexpr float kDeadZone = 0.25f;      // the turn functions' own threshold (both axes)
constexpr float kMaxStick = 8.f;        // the most one frame hands over (8 full sticks); the game's turn is linear in the value

// One axis of a camera's turn: the mid hook right after the game loaded the stick value, and the registers it works with there.
struct Axis {
    uint64_t site;
    uint32_t word;                      // the instruction expected at the site
    int stick;                          // v register: the stick value
    int ease;                           // v register: the factor that starts a turn slowly, -1 = none
    size_t own_rate;                    // camera +: its rate in radians per second at full stick, 0 = the follow camera's
    size_t follow_rate;                 // follow camera +: the same
    size_t invert;                      // camera +: u8, the game's invert option
};

struct StickCamera {
    const char* name;
    Axis x, y;
    std::atomic<uint64_t>* live;        // the clock its updates set
    bool over_world;                    // it runs on under screens and events: play only without them
    // main thread
    int sites = 0;                      // 0 = not checked yet, 1 = main has the expected words, -1 = not: its hooks stay off
    bool playing = false;               // the x hook counted this update as play
    uint64_t last_ns = 0;
    double yaw = 0, pitch = 0;          // mouse turn not handed to the game yet, radians (the stick's dead zone)
    std::atomic<uint64_t> calls{0}, moves{0};
};

StickCamera g_cameras[] = {
    {"photo", {kPhotoStickX, kDeadZoneS1, 10, -1, 0, kCamYawRate, kStickInvertX}, {kPhotoStickY, kDeadZoneS1, 0, -1, 0, kCamPitchRate, kStickInvertY}, &g_photo_ns, false},
    {"room", {kRoomStickX, kDeadZoneS0, 11, 10, kRoomYawRate, 0, kStickInvertX}, {kRoomStickY, kDeadZoneS0, 10, 9, kRoomPitchRate, 0, kStickInvertY}, &g_world_ns, true},
    {"look", {kLookStickX, kDeadZoneS1, 0, -1, 0, kCamYawRate, kStickInvertX}, {kLookStickY, kDeadZoneS1, 0, -1, 0, kCamPitchRate, kStickInvertY}, &g_world_ns, false},
    {"look2", {kLook2StickX, kDeadZoneS1, 0, -1, 0, kCamYawRate, kStickInvertX}, {kLook2StickY, kDeadZoneS1, 0, -1, 0, kCamPitchRate, kStickInvertY}, &g_world_ns, false},
};

bool sites_ok(const State& s, StickCamera& k) {
    if (k.sites == 0) {
        k.sites = rd<uint32_t>(s.base + k.x.site) == k.x.word && rd<uint32_t>(s.base + k.y.site) == k.y.word ? 1 : -1;
        if (k.sites > 0) NXLOG_I(kTag, "%s camera: the mouse turns it (first turn update)", k.name);
        else NXLOG_W(kTag, "%s camera: off: main+0x%llx / main+0x%llx are not the expected hook sites", k.name, static_cast<unsigned long long>(k.x.site),
                     static_cast<unsigned long long>(k.y.site));
    }
    return k.sites > 0;
}

// The turn rate of camera cam on axis a, radians per second at full stick. 0 when unknown.
float rate_of(const State& s, uint64_t cam, const Axis& a) {
    if (!cam || !mem::is_mapped(cam, kStickInvertY + 1)) return 0.f;
    if (a.own_rate) return mem::is_mapped(cam + a.own_rate, 4) ? rd<float>(cam + a.own_rate) : 0.f;
    const uint8_t player = rd<uint8_t>(cam + kStickPlayer);
    const uint64_t mgr = rd<uint64_t>(s.base + kCameraManager);
    if (player > 1 || !mgr) return 0.f;
    const uint64_t rate = mgr + kMgrFollow + player * kMgrFollowStride + a.follow_rate;
    return mem::is_mapped(rate, 4) ? rd<float>(rate) : 0.f;
}

// No screen is up and no event runs for the camera's player. Each change is logged (at most 40 lines): what held the mouse back.
bool world_free(const State& s, uint64_t cam) {
    if (!cam || !mem::is_mapped(cam, kStickPlayer + 1)) return false;
    const uint8_t player = rd<uint8_t>(cam + kStickPlayer);
    if (player > 1) return false;
    const screens::Kind screen = screens::top(s.base, player).kind;
    const bool event = event_running(s, player);
    const bool free = screen == screens::Kind::None && !event;
    static int last[2] = {-1, -1}, lines = 0;
    if (last[player] != (free ? 1 : 0) && lines < 40) {
        ++lines;
        NXLOG_I(kTag, "room camera: player %u %s (screen %s, event %d)", player + 1u, free ? "in play" : "not in play", screens::kind_name(screen), event ? 1 : 0);
    }
    last[player] = free ? 1 : 0;
    return free;
}

// The stick value `stick` with `*pend` radians of turn added, at `rate` radians per second per full stick over frame time dt. Hands over
// what passes the dead zone (up to kMaxStick) and keeps the rest in *pend; returns the value for the game.
float add_turn(float stick, double* pend, float rate, float dt, bool game_inverts) {
    if (*pend == 0 || !(rate > 0.f) || !(dt > 0.f)) return stick;
    const double per_stick = static_cast<double>(rate) * dt * (game_inverts ? -1.0 : 1.0);   // radians the game turns per unit of stick
    double add = *pend / per_stick;
    const double total = std::clamp(static_cast<double>(stick) + add, -static_cast<double>(kMaxStick), static_cast<double>(kMaxStick));
    if (!(total > kDeadZone || total <= -kDeadZone)) return stick;                           // the game would ignore it: keep waiting
    add = total - stick;
    *pend -= add * per_stick;
    if (std::fabs(*pend) < 1e-9) *pend = 0;
    return static_cast<float>(total);
}

// Hands the pending turn of one axis to the game: the look sensitivity's part above 1, then the mouse's.
void hand_over(::Ctx* c, const State& s, StickCamera& k, const Axis& a, double* pend) {
    const uint64_t cam = c->x[19];
    const float rate = rate_of(s, cam, a);
    if (rate == 0.f) return;
    float& reg = c->v[a.stick].f[0];
    const float before = reg, stick = before * s.host->look_over();
    reg = add_turn(stick, pend, rate, c->v[8].f[0], rd<uint8_t>(cam + a.invert) != 0);
    if (reg != stick && a.ease >= 0) c->v[a.ease].f[0] = 1.f;
    if (reg != before) k.moves.fetch_add(1, std::memory_order_relaxed);
}

// After the load of the stick's x. The camera takes look input this frame: the game is in play (input tick); the counts become the turn.
int hook_stick_x(::Ctx* c, uint64_t, void* user) {
    State& s = st();
    StickCamera& k = *static_cast<StickCamera*>(user);
    k.playing = false;
    if (!s.host || !sites_ok(s, k)) return 0;
    k.calls.fetch_add(1, std::memory_order_relaxed);
    const uint64_t now = mono_ns();
    k.live->store(now, std::memory_order_relaxed);
    if (k.over_world && !world_free(s, c->x[19])) return 0;
    if (k.last_ns == 0 || now - k.last_ns > s.grace_ns) k.yaw = k.pitch = 0;   // it was away: nothing from the last time
    k.last_ns = now;
    k.playing = true;
    double dx = 0, dy = 0;
    s.host->input_tick(&dx, &dy);
    if (hid::jc2_mouse_active()) {                  // the Joy-Con 2 mouse has the mouse: it is not the camera's
        if (dx != 0 || dy != 0) s.mm_dropped.fetch_add(1, std::memory_order_relaxed);
        dx = dy = 0;
    }
    if (!s.mouse_cam.load(std::memory_order_relaxed)) dx = dy = 0;
    if (dx != 0 || dy != 0) {
        const play::MouseSettings& m = s.host->settings().mouse;
        // as the follow camera: mouse right = stick right, mouse dy = stick y
        k.yaw += dx * m.yaw_rad * (m.invert_x ? -1.0 : 1.0);
        k.pitch += dy * m.pitch_rad * (m.invert_y ? -1.0 : 1.0);
        s.host->aim_applied(dx, dy);
    }
    hand_over(c, s, k, k.x, &k.yaw);
    return 0;
}

// After the load of the stick's y (the same call of the turn function, after the x part).
int hook_stick_y(::Ctx* c, uint64_t, void* user) {
    State& s = st();
    StickCamera& k = *static_cast<StickCamera*>(user);
    if (s.host && k.playing) hand_over(c, s, k, k.y, &k.pitch);
    return 0;
}

}  // namespace

void install_stick_cameras(State& s) {
    for (StickCamera& k : g_cameras) {
        s.hooks->add_mid(s.base + k.x.site, &hook_stick_x, &k);
        s.hooks->add_mid(s.base + k.y.site, &hook_stick_y, &k);
    }
}

int stick_cameras_status(char* buf, size_t n) {
    int len = 0;
    for (const StickCamera& k : g_cameras) {
        if (len < 0 || static_cast<size_t>(len) >= n) break;
        len += std::snprintf(buf + len, n - static_cast<size_t>(len), " %s=%llu %s_moves=%llu", k.name, static_cast<unsigned long long>(k.calls.load()), k.name,
                             static_cast<unsigned long long>(k.moves.load()));
    }
    return len;
}

}  // namespace nxrt::games::pkp::play_detail
