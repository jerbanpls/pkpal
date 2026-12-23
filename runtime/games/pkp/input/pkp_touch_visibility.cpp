// SPDX-License-Identifier: GPL-3.0-or-later
// Game layer, touch mode 2's controls: visible or not (pkp_touch_visibility.h).
// Visible: the tick's rule (world up, player loaded, no input lock) and the game's own HUD (frame()): the move HUD, the HUD pouch or the
// interaction cross in a current picture within kHudGoneNs. The game hides its HUD for door and area loads, fades, a resident's
// give-item animation and event scenes, none of which drop the tick's rule. Shown again only kHudBackNs
// after the HUD came back (no flicker through a gap), drawn with a kFadeNs fade either way. Until the move HUD or the pouch was seen
// once, the tick's rule alone once it held kNoHudNs (then kept: a save with neither; the first world load draws its HUD seconds after the
// player is loaded, desk run: 8 s). Both start over when the player object is unloaded (quit to the title, a world
// reload), so a later load in a save with no HUD is not shown from its first frame.
// A stall is not the HUD gone: while the controls are shown, a main-thread frame gap above kFadeNs (a hitch, a resume from
// the background) moves the HUD's last-seen time on by the gap's excess over kFadeNs, so a load whose frames all come 160 ms or more
// apart still hides them (crediting the whole gap kept them up through it); no credit when the picture after the gap is
// fresh and holds no HUD part (a real hide, not a stall). Hidden controls are left alone: moved then, it showed them for half a second
// in a load with no HUD part drawn (a phone run at 20 fps). A game-thread stall leaves the picture stale (no
// HUD part in a current picture, as in a real load): that is still counted, and the hide line carries the picture's age and the frame
// gap to tell the two apart in a tester log. A hide by the HUD rule alone never lets go of a held control (input/pkp_touch.cpp drops
// them only when world() is false).
#include "input/pkp_touch_visibility.h"
#include "core/pkp_guest.h"
#include "core/pkp_layout.h"
#include "input/pkp_aim.h"
#include "ui/pkp_menu_picture.h"

#include <algorithm>
#include <atomic>

#include "nxrt/log.h"

namespace nxrt::games::pkp::touch_visibility {
namespace {

// The HUD rule: a picture is kept at least every 150 ms, so a HUD part missing this long is gone, not between two keeps
constexpr uint64_t kHudGoneNs = 250'000'000, kHudBackNs = 200'000'000, kFadeNs = 150'000'000, kNoHudNs = 15'000'000'000;
constexpr uint64_t kRealHideNs = 1'000'000'000;   // the HUD absent this long in fresh pictures: a real hide, held controls let go
constexpr uint64_t kGapLogNs = 10'000'000'000;   // frame gap lines at most this often
constexpr uint64_t kWaitLogNs = 5'000'000'000;   // the world up this long with the HUD not yet seen: logged once

struct State {
    std::atomic<bool> shown{false};          // the last tick: world up, not input-locked
    std::atomic<uint8_t> off_why{1};         // the last tick: 0 shown, 1 no world (a screen, the player not loaded), 2 input lock
    std::atomic<bool> on{false};             // frame(): the tick's rule and the HUD rule
    std::atomic<float> alpha{0.f};           // frame(): the fade (0 hidden .. 1 shown), the draw's alpha factor
    uint64_t hud_ns = 0, hud_back_ns = 0, hud_gone_ns = 0, last_ns = 0;   // main thread: a HUD part last seen, back since, gone since
    uint64_t ok_ns = 0;                      // main thread: the tick's rule holds since (0: it does not)
    bool no_hud = false;                     // main thread: the tick's rule held kNoHudNs with no HUD ever seen (kept until one is)
    bool hud_ever = false;                   // main thread: the move HUD or the pouch was seen once (else the tick's rule alone)
    uint64_t gap_log_ns = 0;                 // main thread: the last frame gap line (kGapLogNs apart), gaps credited since
    uint32_t gaps = 0;
    uint64_t real_ns = 0;                    // main thread: no HUD part in fresh pictures since (0: a part, or a stale picture)
    std::atomic<bool> real{false};           // frame(): that held kRealHideNs (real_hide())
    bool wait_logged = false;                // main thread: the wait for the first HUD was logged (this world up)
    std::atomic<bool> unloaded{false};       // tick: the player object was unloaded since frame() last looked
    std::atomic<uint32_t> unloads{0};        // frame(): frames that found the player unloaded (loads())
};
State g;

}  // namespace

void tick(bool world) {
    bool v = false;
    const uint64_t player = aim::player();
    if (!player) g.unloaded.store(true, std::memory_order_relaxed);
    if (world) {
        v = player && guest::ok(player + layout::kInputLock, 1) && !(guest::rd<uint8_t>(player + layout::kInputLock) & layout::kInputLockBit);
    }
    g.off_why.store(v ? 0 : world ? 2 : 1, std::memory_order_relaxed);
    g.shown.store(v, std::memory_order_relaxed);
}

void frame(uint64_t now, bool have, bool pouch, bool bubble) {
    // the HUD rule (file comment): gone when no part was seen for kHudGoneNs, back kHudBackNs after one came back
    const uint64_t gap = g.last_ns ? now - g.last_ns : 0;
    const int age = menu_picture::age_ms();
    const bool fresh_empty = age >= 0 && age * 1'000'000ull < kFadeNs && !(have || pouch || bubble);
    if (gap > kFadeNs && g.hud_ns && !fresh_empty && g.on.load(std::memory_order_relaxed)) {   // a stall (never a show)
        g.hud_ns += gap - kFadeNs;
        ++g.gaps;
        if (now - g.gap_log_ns >= kGapLogNs) {   // rate-limited: 150 to 210 ms gaps come every 10 to 20 s on a hot phone at 20 fps
            NXLOG_I("touch", "touch controls: frame gap %.0f ms (picture age %d ms): %.0f ms not counted as the game HUD gone (%u gaps since the "
                             "last line)", static_cast<double>(gap) / 1e6, age, static_cast<double>(gap - kFadeNs) / 1e6, g.gaps);
            g.gap_log_ns = now, g.gaps = 0;
        }
    }
    const bool unloaded = g.unloaded.exchange(false, std::memory_order_relaxed);
    if (unloaded) g.unloads.fetch_add(1, std::memory_order_relaxed);
    if (unloaded && (g.hud_ever || g.no_hud)) {
        NXLOG_I("touch", "touch controls: the player was unloaded: the HUD rule starts over (HUD seen %d, world rule alone %d)", g.hud_ever,
                g.no_hud);
        g.hud_ever = g.no_hud = false;
    }
    g.real_ns = !g.hud_ever || !fresh_empty ? 0 : g.real_ns ? g.real_ns : now;
    g.real.store(g.real_ns && now - g.real_ns >= kRealHideNs, std::memory_order_relaxed);
    if (have || pouch) g.hud_ever = true;
    if (have || pouch || bubble) {
        if (!g.hud_ns || now - g.hud_ns > kHudGoneNs) g.hud_back_ns = now;
        g.hud_ns = now;
    }
    const bool gone = g.hud_ever && now - g.hud_ns > kHudGoneNs;
    const bool tick_ok = g.shown.load(std::memory_order_relaxed), was = g.on.load(std::memory_order_relaxed);
    g.ok_ns = !tick_ok ? 0 : g.ok_ns ? g.ok_ns : now;
    g.no_hud = !g.hud_ever && (g.no_hud || (tick_ok && now - g.ok_ns >= kNoHudNs));
    if (!tick_ok || g.hud_ever) g.wait_logged = false;
    else if (!g.no_hud && !g.wait_logged && now - g.ok_ns >= kWaitLogNs) {   // the first world load: a reason for the empty screen
        g.wait_logged = true;
        NXLOG_I("touch", "touch controls: still hidden, waiting for the game's HUD (world up %.0f ms, picture age %d ms; the world rule alone "
                         "after %.0f s)", static_cast<double>(now - g.ok_ns) / 1e6, menu_picture::age_ms(), static_cast<double>(kNoHudNs) / 1e9);
    }
    const bool on = tick_ok && !gone && (was || (g.hud_ever ? now - g.hud_back_ns >= kHudBackNs : g.no_hud));
    if (on != was) {
        g.on.store(on, std::memory_order_relaxed);
        if (on && g.hud_ever)
            NXLOG_I("touch", "touch controls: shown (game HUD back for %.0f ms, move HUD %d, pouch %d, cross %d; hidden %.0f ms)",
                    static_cast<double>(now - g.hud_back_ns) / 1e6, have, pouch, bubble,
                    g.hud_gone_ns ? static_cast<double>(now - g.hud_gone_ns) / 1e6 : 0.);
        else if (on) NXLOG_I("touch", "touch controls: shown (world up %.0f ms; the move HUD and the pouch never seen: the world rule alone)",
                             static_cast<double>(now - g.ok_ns) / 1e6);
        else if (!tick_ok)
            NXLOG_I("touch", "touch controls: hidden (%s)",
                    g.off_why.load(std::memory_order_relaxed) == 2 ? "input lock" : "no world: a screen or the player not loaded");
        else NXLOG_I("touch", "touch controls: hidden (game HUD gone, last seen %.0f ms ago; picture age %d ms, frame gap %.0f ms)",
                     static_cast<double>(now - g.hud_ns) / 1e6, menu_picture::age_ms(), static_cast<double>(gap) / 1e6);
        if (!on) g.hud_gone_ns = now;
    }
    // the fade: kFadeNs from one end to the other, at the main thread's frame pace
    const float dt = g.last_ns ? static_cast<float>(std::min<uint64_t>(now - g.last_ns, kFadeNs)) / static_cast<float>(kFadeNs) : 1.f;
    g.last_ns = now;
    const float a = g.alpha.load(std::memory_order_relaxed);
    g.alpha.store(on ? std::min(1.f, a + dt) : std::max(0.f, a - dt), std::memory_order_relaxed);
}

void reset() {
    if (!g.hud_ever && !g.ok_ns && !g.on.load(std::memory_order_relaxed) && g.alpha.load(std::memory_order_relaxed) == 0.f) return;
    g.on.store(false, std::memory_order_relaxed);
    g.alpha.store(0.f, std::memory_order_relaxed);
    g.hud_ns = g.hud_back_ns = g.hud_gone_ns = g.last_ns = g.ok_ns = 0;
    g.no_hud = g.hud_ever = false;
}

bool on() { return g.on.load(std::memory_order_relaxed); }

bool real_hide() { return g.real.load(std::memory_order_relaxed); }

bool world() { return g.shown.load(std::memory_order_relaxed); }

float alpha() { return g.alpha.load(std::memory_order_relaxed); }

uint32_t loads() { return g.unloads.load(std::memory_order_relaxed); }

}  // namespace nxrt::games::pkp::touch_visibility
