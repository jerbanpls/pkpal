// SPDX-License-Identifier: GPL-3.0-or-later
// Faster walking (pkp_walk_speed.h).
//
// How the game moves a character on the ground (main 3.0.0, static reading):
//  * 0x75d670 (x0 = the movement object, x1 = the movement controller) is the per-frame movement code: the 3.0.0 copy of 2.0.1a's
//    0x6daf30, which pkp_jump.cpp describes. Its three air adds (the controller's virtual +0x40, 0x790364) are at 0x75e12c, 0x75e2d0
//    and 0x75e310.
//  * The ground move is built before those: s8 = movement object + 0x2c times a record's + 8 (the speed the walk or run gives), then
//    times the character's own speed factor, the float at character + 0x25c0 (the getter 0x2a5a1c, called at 0x75d990; the game sets it
//    to 1.0 at 0x2a2ac8 and from its tables at 0x2942f8 / 0x2944f8). The fmul at 0x75d994 applies it; x22 is the character (the movement
//    component's virtual +0x18, its owner). A movement object whose flags (+0x58) have bit 48 set (a move to a set point, as in a scripted
//    walk) jumps over the factor, so over the hook too.
//    The move (0, 0, s8) is turned to the facing and added to the controller at 0x75df84; the controller's own update then moves the
//    character there (0x7991e8 records the step, 0x799200 sets the position).
//
// One mid hook at 0x75d994 (its site is in recomp/games/pkp/main.sites): for the local player, on the ground (body flag bit 3 clear, as
// pkp_jump.cpp reads it) and outside Link Play, it multiplies s0 (the factor just read) by walk_speed / 100 before the game uses it. The
// factor in memory is not written, so the game's own speed effects stay as they are and 100 gives the game's speed back at once. The
// animation plays at its own rate (the feet may slide at high values). Other characters and scripted walks are untouched. A running jump
// carries the faster ground speed when jump_momentum is on (it averages the steps made), up to that mod's own limit.
// Link Play: off, host and visitor alike: a player's position reaches the other side through the game's own sync, whose limits are not
// mapped. The world server and its client are programs of their own (world/), whose feature lists do not have this one.
#include "input/pkp_walk_speed.h"

#include <atomic>
#include <cmath>
#include <utility>

#include "core/pkp_game_version.h"
#include "core/pkp_guest.h"
#include "core/pkp_layout.h"
#include "core/pkp_settings.h"
#include "core/pkp_site_check.h"
#include "nxrt/log.h"

namespace nxrt::games::pkp {
namespace {

constexpr const char* kTag = "pkp";

constexpr HookSite kFactorUse = {M(0x75d994), 0x1e200908u, false};   // fmul s8, s8, s0: s0 = character + 0x25c0, x22 = the character
constexpr uint64_t kBody = 0x19c8, kBodyFlags = 0xb8;                // as pkp_jump.cpp
constexpr uint64_t kAirborne = 0x8;

// Atomics: the hook runs on whichever thread moves the character.
struct State {
    uint64_t base = 0;
    HookSet* pending_hooks = nullptr;    // set by install, taken by the first frame
    std::atomic<uint32_t> gen{~0u};      // settings::generation() that percent was read at
    std::atomic<int> percent{100};
    std::atomic<uint8_t> refused{0};     // the reasons already logged
    std::atomic<bool> applied{false};    // the first faster step is logged
};
State g;

// The Live key, read again only when a setting changed.
int percent() {
    if (const uint32_t gen = settings::generation(); gen != g.gen.load(std::memory_order_relaxed)) {
        g.gen.store(gen, std::memory_order_relaxed);
        const int now = static_cast<int>(settings::get_int(settings::Key::WalkSpeed));
        if (g.percent.exchange(now, std::memory_order_relaxed) != now) NXLOG_I(kTag, "faster walking: %d%%", now);
    }
    return g.percent.load(std::memory_order_relaxed);
}

enum Refusal : uint8_t { kNoPlayer = 1, kNoState = 2, kSession = 4, kNoBody = 8, kBadFactor = 16 };
// Leaves the game's speed, saying why once per reason.
int refuse(Refusal r, const char* why) {
    if (!(g.refused.fetch_or(r, std::memory_order_relaxed) & r)) NXLOG_I(kTag, "faster walking: the game's own speed: %s", why);
    return 0;
}

int hook_factor_use(::Ctx* c, uint64_t, void*) {
    const int pct = percent();
    if (pct <= 100) return 0;
    const uint64_t mgr = guest::deref(g.base + layout::kPlayerManager);
    const uint64_t player = mgr ? guest::deref(mgr + layout::kManagerPlayer) : 0;
    if (!player) return refuse(kNoPlayer, "the local player was not found");
    if (c->x[22] != player) return 0;   // another character
    const uint64_t state = guest::deref(g.base + layout::kGameState);
    uint8_t session = 0;
    if (!state || !guest::read(state + layout::kStateSession, session)) return refuse(kNoState, "the game state was not read");
    // Bit 0 only, as the game's own kIsOnline reads it: other bits of this byte are set in single-player too.
    if (session & layout::kSessionOnline) return refuse(kSession, "a Link Play session is open");
    const uint64_t body = guest::deref(player + kBody);
    uint64_t flags = 0;
    if (!body || !guest::read(body + kBodyFlags, flags)) return refuse(kNoBody, "the body flags were not read");
    if (flags & kAirborne) return 0;   // pkp_jump.cpp's business
    const float f = c->v[0].f[0];
    if (!std::isfinite(f)) return refuse(kBadFactor, "the game's speed factor is not a number");
    c->v[0].f[0] = f * static_cast<float>(pct) / 100.0f;
    if (!g.applied.load(std::memory_order_relaxed) && !g.applied.exchange(true, std::memory_order_relaxed))
        NXLOG_I(kTag, "faster walking: first step at %d%% (the game's factor %.2f)", pct, static_cast<double>(f));
    return 0;
}

void install(const FeatureInstall& in) {
    g.base = in.base;
    g.pending_hooks = &in.hooks;
}

// Play mode's frame: main is loaded after install, so the first call checks the site and adds the hook.
void frame(bool, double, play::GameFrame*) {
    HookSet* hooks = std::exchange(g.pending_hooks, nullptr);
    if (!hooks) return;
    uint32_t word = 0;
    if (!site_ok(g.base, kFactorUse, &word)) {
        NXLOG_W(kTag, "faster walking: off: main+0x%llx is not the expected hook site (word %08x, expected %08x)%s",
                static_cast<unsigned long long>(kFactorUse.site), word, kFactorUse.word,
                site_missing_from_lift(kFactorUse, word) ? ": the game needs Set up again" : "");
        return;
    }
    hooks->add_mid(g.base + kFactorUse.site, &hook_factor_use);
    NXLOG_I(kTag, "faster walking: ready (mid hook main+0x%llx)", static_cast<unsigned long long>(kFactorUse.site));
}

void remove() {
    g.pending_hooks = nullptr;
    g.gen = ~0u;
    g.percent = 100;
    g.refused = 0;
    g.applied = false;
}

}  // namespace

const Feature kWalkSpeedFeature = {.name = "walk_speed", .install = &install, .remove = &remove, .frame = &frame};

}  // namespace nxrt::games::pkp
