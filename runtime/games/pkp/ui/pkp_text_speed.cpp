// SPDX-License-Identifier: GPL-3.0-or-later
// Text speed (pkp_text_speed.h).
//
// How the game reveals message text (main 3.0.0, static reading):
//   The text object (0x1f18 bytes, made by 0xf8d5e4, its frame 0xf8ad20 reached through 0xf8d474) keeps f32 +0x208, the letters shown so
//   far (a fraction carried from frame to frame), and f32 +0x200, the letters it adds per frame. At the top of every frame 0xf8ad20 calls
//   0xf8b104 (its only caller), which works the rate out afresh: the game's per-language value (the parameter table at
//   *(main + 0x3852568) + 0x18, +0xc0 + language * 4, in hundredths; the language is main + 0x3852570), times a float the game looks up
//   through main + 0x36e3e38 by the object's s8 +0x220 (1.0 without it; not identified), or 0 while the reveal is held (byte +0x1f0f),
//   times the game's own hurry factor while byte +0x1f0e is set (+0xbc of the table). It stores the product with "str s0, [x19, #0x200]"
//   at 0xf8b254. The reveal 0xf8b280 (called in state 3) then adds +0x200 times the frame step (main + 0x3640440, 1.0 in the image) to
//   +0x208 and puts out the letters between the old and the new whole count, stopping early at a pause tag (+0x20c) or the end of the box.
//
// One mid hook on that store (its site is in recomp/games/pkp/main.sites) multiplies s0 by the chosen factor before it is written. The
// rate is rebuilt every frame, so nothing builds up and position 0 is the game's value untouched. A held reveal (rate 0) stays held. Pause
// tags, page ends and the wait for the button press are other states of the same object and are not touched: no message is skipped.
// Only this player's drawing changes: the hook reads and writes no game memory and the code around it sends nothing, so it stays on in
// Link Play. "At once" is a large factor, not a jump to the end: the reveal's own loop puts out many letters in one frame (it is built for
// more than one letter a frame), so the game's per-letter steps still run.
#include "ui/pkp_text_speed.h"

#include <atomic>
#include <iterator>
#include <utility>

#include "core/pkp_game_version.h"
#include "core/pkp_guest.h"
#include "core/pkp_settings.h"
#include "core/pkp_site_check.h"
#include "nxrt/log.h"

namespace nxrt::games::pkp {
namespace {

constexpr const char* kTag = "pkp";

constexpr HookSite kRateStore = {M(0xf8b254), 0xbd020260u, false};   // in 0xf8b104: str s0, [x19, #0x200] (the text object's letters per frame)
constexpr float kFactors[] = {1.0f, 2.0f, 4.0f, 100.0f};   // text_speed 0..3: the game's own, fast, faster, at once
constexpr float kRateMax = 1.0e6f;                  // above it: not a rate

uint64_t g_base = 0;
HookSet* g_pending_hooks = nullptr;    // set by install, taken by the first frame
std::atomic<uint32_t> g_gen{~0u};      // settings::generation() that g_factor was read at
std::atomic<float> g_factor{1.0f};

// The Live key, read again only when a setting changed.
float factor() {
    if (const uint32_t gen = settings::generation(); gen != g_gen.load(std::memory_order_relaxed)) {
        g_gen.store(gen, std::memory_order_relaxed);
        const int64_t pos = settings::get_int(settings::Key::TextSpeed);
        const float now = pos >= 0 && pos < static_cast<int64_t>(std::size(kFactors)) ? kFactors[pos] : 1.0f;
        if (g_factor.exchange(now, std::memory_order_relaxed) != now) NXLOG_I(kTag, "text speed: x%d", static_cast<int>(now));
    }
    return g_factor.load(std::memory_order_relaxed);
}

int hook_rate_store(::Ctx* c, uint64_t, void*) {
    const float f = factor();
    if (f == 1.0f) return 0;
    const float v = c->v[0].f[0];
    if (!(v > 0.0f) || v > kRateMax) return 0;   // held (0), or not a rate (NaN, garbage): left as the game made it
    c->v[0].f[0] = v * f;
    return 0;
}

void install(const FeatureInstall& in) {
    g_base = in.base;
    g_pending_hooks = &in.hooks;
}

// Play mode's frame: main is loaded after install, so the first call checks the site and adds the hook.
void frame(bool, double, play::GameFrame*) {
    HookSet* hooks = std::exchange(g_pending_hooks, nullptr);
    if (!hooks) return;
    uint32_t word = 0;
    if (!site_ok(g_base, kRateStore, &word)) {
        NXLOG_W(kTag, "text speed: off: main+0x%llx is not the expected hook site (word %08x, expected %08x)%s",
                static_cast<unsigned long long>(kRateStore.site), word, kRateStore.word,
                site_missing_from_lift(kRateStore, word) ? ": the game needs Set up again" : "");
        return;
    }
    hooks->add_mid(g_base + kRateStore.site, &hook_rate_store);
    NXLOG_I(kTag, "text speed: ready (mid hook main+0x%llx)", static_cast<unsigned long long>(kRateStore.site));
}

void remove() {
    g_pending_hooks = nullptr;
    g_gen = ~0u;
    g_factor = 1.0f;
}

}  // namespace

const Feature kTextSpeedFeature = {.name = "text_speed", .install = &install, .remove = &remove, .frame = &frame};

}  // namespace nxrt::games::pkp
