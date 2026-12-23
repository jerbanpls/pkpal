// SPDX-License-Identifier: GPL-3.0-or-later
// Game layer, native touch: the world's prompt list held shown (pkp_touch_guide.h). No hook site is needed (the Android build's
// library has none there): the touch feature's tick does what the list's own frame update (main+0xf62efc) does
// when its timer runs out, whenever the list reads hidden or hiding (+kWidgetShown not 1 / 2): it runs the timer out and calls the
// game's show. Only while the update's first condition holds, kHudAllows(player) (the world HUD's widget up and active; the caller
// already requires no screen on the stack and the player loaded): where it fails the list is left alone.
// What stays the game's (at 60 fps):
// - Standing: without the timer write the update hid the list again in every frame (state 3 at each tick for seconds after the bag
//   closed); with it the list stays shown.
// - While the player's state lacks the "guide may show" bit (a walk, an action, and about 0.95 s after a screen closes) the update
//   hides the list in every frame and the tick shows it again: each restarts its animation, so a list that was shown mostly stays
//   drawn (in 5 of 6 frames during a walk) and a hidden one (after a screen) only flickers in; it is steady once the bit is back.
//   Showing it at once instead (the show with no in-animation, +0x20 = -1 around the call) drew it sliding out: not used.
// - So the list cannot be held drawn through that second (at 20 fps it stays hidden 1.05 to 1.6 s after a close: the bit comes back
//   about 1.05 s after it, the in-animation takes another 0.35 s). The tick tells the touch map when the list reads shown (state
//   2) and the touch map keeps its frames then and takes taps on them while the game hides it (ui/pkp_touch_map.h remember).
// Hold::Hidden (mode 2): the timer is held at kHeldTimer in every tick, so the update never runs it out and never shows the list
// (with the hide alone a standing player saw it come back: the update showed it again after each hide, and the hide's out-animation
// is drawn), and the game's hide (kWidgetHide) runs whenever it reads showing or shown (a list shown before mode 2, or shown by the
// game while the tick did not run: a screen, an area load). The touch map is never told it reads shown. The key guide client drops
// kGuideChangeMoves and kGuideTakeOut from a widget's entries before its layout pass while visuals() (the handy row is laid out
// again in every frame while shown, so the drop holds from the next frame on; a pad back lays them out again). A set holding the
// item verb (kGuideItemVerb: an item in hand) is left alone: with the move change dropped from a berry's {verb, put-away, put-in-bag,
// move change} the verb's part showed its dot with no text (the game fills that text by another path, by the part's place); the
// game does not draw the move change prompt there anyway.
#include "ui/pkp_touch_guide.h"
#include "core/pkp_guest.h"
#include "core/pkp_layout.h"
#include "input/pkp_aim.h"
#include "input/pkp_touch_mode.h"
#include "ui/pkp_key_guide.h"
#include "ui/pkp_touch_map.h"

#include <atomic>

#include "nxrt/log.h"

namespace nxrt::games::pkp::touch_guide {
namespace {

constexpr const char* kTag = "touch";
constexpr float kHeldTimer = 1.f;   // s: far more than one tick takes off it
constexpr uint32_t kZoneTicks = 6;  // the zone test's period (0.3 s at 20 fps: a pinch reads it seconds after the player stopped)

using guest::ok;
using guest::rd;

struct State {
    bool missing_logged = false;
    uint64_t shows = 0;
    int camera_logged = -1;        // the flag's last logged value (game thread)
    std::atomic<int> zone{-1};     // camera_flag(): the zone test's last answer
    int zone_logged = -1;
    uint32_t ticks = 0;
    bool gate_logged = false;      // "the HUD is not allowed" logged for the current run of refusals
};
State g;

// Player 1's prompt list widget from the UI object list (entry kClassPromptList, as main+0xff121c finds class 0x8c), 0 when a link
// is missing or the vtable is another class's.
uint64_t widget(uint64_t base) {
    const uint64_t owner = guest::deref(base + layout::kUiOwner);
    if (!ok(owner, layout::kUiCount + 8) || rd<uint64_t>(owner + layout::kUiCount) <= layout::kClassPromptList) return 0;
    const uint64_t entry = guest::deref(rd<uint64_t>(owner + layout::kUiList) + layout::kClassPromptList * 8ull);
    const uint64_t holder = guest::deref(entry);
    if (!ok(holder, 16) || rd<uint64_t>(holder + 8) == 0) return 0;
    const uint64_t w = guest::deref(rd<uint64_t>(holder));
    return ok(w, layout::kPromptListTimer + 4) && rd<uint64_t>(w) == base + layout::kPromptListVtable ? w : 0;
}

// Key guide client (guest thread), before the layout pass: the two handy row entries dropped in mode 2.
void laying_out(::Ctx*, uint64_t widget) {
    if (!touch_mode::visuals()) return;
    key_guide::Entries e;
    if (!key_guide::entries(widget, &e)) return;
    for (uint64_t i = 0; i < e.count; ++i)   // an item in hand: its verb's text goes to a part by place, so the set is left as it is
        if (e.id(i) == layout::kGuideItemVerb) return;
    for (bool again = true; again && key_guide::entries(widget, &e);) {
        again = false;
        for (uint64_t i = 0; i < e.count && !again; ++i)
            if (e.id(i) == layout::kGuideChangeMoves || e.id(i) == layout::kGuideTakeOut) again = e.remove(i);
    }
}

}  // namespace

int camera_flag() { return g.zone.load(std::memory_order_relaxed); }

void install() { key_guide::add({.name = "touch guide", .laying_out = &laying_out}); }

void tick(::Ctx* c, uint64_t base, bool world, Hold hold) {
    const uint64_t w = world ? widget(base) : 0;
    const int32_t state = w ? rd<int32_t>(w + layout::kWidgetShown) : 0;
    // the touch map keeps its frames while the list reads shown; a held-hidden list is never shown to it
    touch_map::set_prompt_list_shown(hold != Hold::Hidden && w && state == layout::kWidgetStateShown);
    const bool mode2 = hold == Hold::Hidden;
    const int cam = mode2 && w && ok(w + layout::kPromptListCamera, 1) ? rd<uint8_t>(w + layout::kPromptListCamera) : -1;
    // Mode 2 only. The game's feeder calls the zone test only while kHudAllows holds (the zone object may be torn down in a load, the
    // title, a cutscene): no call outside it, the last answer kept. Through a screen the answer is kept too; -1 once the player is
    // unloaded or outside mode 2. The first world tick after a screen calls at once (a pinch right after a menu closes).
    bool hud = false;
    if (mode2 && world && w && g.ticks % kZoneTicks == 0) {
        const uint64_t sp = guest::scratch(c);
        const uint64_t player = guest::call(c, base + layout::kWidgetPlayer, w + layout::kWidgetPlayerArg, 0, 0, 0, 0, sp) & 0xff;
        hud = guest::call(c, base + layout::kHudAllows, player, 0, 0, 0, 0, sp) & 1;
        if (!hud && !g.gate_logged) NXLOG_I(kTag, "touch guide: the HUD is not allowed, the zone test waits (last answer %d kept)", g.zone.load());
        g.gate_logged = !hud;
    }
    if (!mode2 || (!world && !aim::player_live())) {
        g.zone.store(-1, std::memory_order_relaxed);
        g.ticks = 0;
    } else if (!world) {
        g.ticks = 0;
    } else if (g.ticks++ % kZoneTicks == 0 && hud) {   // the feeder's own read: the player's class slot (only on that class's vtable)
        const uint64_t pl = aim::player();
        const uint64_t vt = pl && ok(pl, 8) ? rd<uint64_t>(pl) : 0;
        const int z = vt == base + layout::kPlayerVtable && ok(vt + layout::kPlayerInZone, 8)
                          ? static_cast<int>(guest::call(c, rd<uint64_t>(vt + layout::kPlayerInZone), pl, 0, 0, 0, 0, guest::scratch(c)) & 1)
                          : -1;
        g.zone.store(z, std::memory_order_relaxed);
        if (z != g.zone_logged) {
            NXLOG_I(kTag, "touch guide: the player's zone test (camera distance) %d -> %d (prompt list flag %d)", g.zone_logged, z, cam);
            g.zone_logged = z;
        }
    }
    if (mode2 && cam >= 0 && cam != g.camera_logged) {   // not for the -1 of every screen in between
        NXLOG_I(kTag, "touch guide: prompt list camera distance flag %d -> %d (list state %d, %s)", g.camera_logged, cam, state,
                hold == Hold::Hidden ? "held hidden" : hold == Hold::Shown ? "held shown" : "the game's");
        g.camera_logged = cam;
    }
    if (!world || hold == Hold::None) return;
    if (!w) {
        if (!g.missing_logged) NXLOG_I(kTag, "touch guide: no prompt list widget of class 0x%x, the list is left alone", layout::kClassPromptList);
        g.missing_logged = true;
        return;
    }
    if (hold == Hold::Hidden) {
        guest::wr<float>(w + layout::kPromptListTimer, kHeldTimer);
        if (state == layout::kWidgetShowing || state == layout::kWidgetStateShown) guest::call(c, base + layout::kWidgetHide, w, 0, 0, 0, 0, guest::scratch(c));
        return;
    }
    if (state == layout::kWidgetShowing || state == layout::kWidgetStateShown) return;   // showing or shown: a show now would restart its animation
    const uint64_t sp = guest::scratch(c);
    const uint64_t player = guest::call(c, base + layout::kWidgetPlayer, w + layout::kWidgetPlayerArg, 0, 0, 0, 0, sp) & 0xff;
    if (!(guest::call(c, base + layout::kHudAllows, player, 0, 0, 0, 0, sp) & 1)) return;
    // The timer run out: the update leaves a shown list shown while the player stands (it hides it again only while the timer runs
    // or the player acts, and then reloads the timer itself).
    guest::wr<float>(w + layout::kPromptListTimer, 0.f);
    guest::call(c, base + layout::kWidgetShow, w, 0, 0, 0, 0, sp);
    if (g.shows++ % 600 == 0) NXLOG_I(kTag, "touch guide: prompt list shown from state %d (%llu shows so far)", state, static_cast<unsigned long long>(g.shows));
}

}  // namespace nxrt::games::pkp::touch_guide
