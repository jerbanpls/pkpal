// SPDX-License-Identifier: GPL-3.0-or-later
// Repairs of three bugs of game 3.0.0 itself (pkp_game_fixes.h), the ones its next update repairs too. Always on, and nothing here writes
// to the save. Another version of the game never gets them: main of another build stops the boot.
//
// The snowflake party cooking pot. Nobody could cook at it before the request for the ordinary party cooking pot was done, although the
// two have nothing to do with each other. The cooking station asks for that request twice: before it shows the prompt, and when A is
// pressed. Both questions are answered with yes for the snowflake pot. The ordinary pot still waits for its request, and what the game
// says about Cloud Islands comes after these two questions and stays.
//
// The English text of the 100,000-point photo challenge says 10,000. The game counts to 100,000, as its other languages say. The text is
// corrected where the game looks up a challenge's title and description, in a copy; the game's own text is not touched.
//
// The Professor's Headpiece. An accessory on Professor Tangrowth could stay on him for good: the game puts it on him by one set of
// questions and offers the button that takes it off by another. Where its own rule for the button says no, the Professor alone still
// gets it while he wears something, except from a visitor of another town, whom the game refuses everywhere. Which question said no
// goes to the log.
//
// Every hook is a mid hook on the instruction after the game's own question, with the answer in x0 (sites: recomp/games/pkp/main.sites).
#include "core/pkp_game_fixes.h"

#include <atomic>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <utility>

#include "core/pkp_game_version.h"
#include "core/pkp_guest.h"
#include "core/pkp_layout.h"
#include "core/pkp_site_check.h"
#include "nxrt/log.h"

namespace nxrt::games::pkp {
namespace {

constexpr const char* kTag = "game_fixes";

uint64_t g_base = 0;
HookSet* g_pending_hooks = nullptr;   // set by install, taken by the first frame

// ---------------------------------------------------------------- the snowflake party cooking pot
constexpr HookSite kPotPrompt = {M(0x9193c4), 0x3607fa20u, false};    // tbz w0, #0: the request is not done; x20 = the station
constexpr HookSite kPotPressed = {M(0x9185e0), 0x36003100u, false};   // the same; x19 = the station
constexpr uint64_t kIsSnowflakePot = M(0x922228);                     // (station) -> bit 0

std::atomic<uint32_t> g_pot_logs{0};

int pot(::Ctx* c, uint64_t station, const char* when) {
    if ((c->x[0] & 1) || !(guest::call(c, g_base + kIsSnowflakePot, station) & 1)) return 0;
    c->x[0] = 1;
    // The prompt is asked for every frame somebody stands there.
    if (g_pot_logs.fetch_add(1, std::memory_order_relaxed) < 4)
        NXLOG_I(kTag, "snowflake party cooking pot (%s): open without the request", when);
    return 0;
}
int hook_pot_prompt(::Ctx* c, uint64_t, void*) { return pot(c, c->x[20], "prompt"); }
int hook_pot_pressed(::Ctx* c, uint64_t, void*) { return pot(c, c->x[19], "A pressed"); }

// ---------------------------------------------------------------- the photo challenge's text
// ldr x19, [sp, #16]: the end of either lookup; x0 = the text (UTF-8), w19 = the challenge.
constexpr HookSite kChallengeTexts[2] = {{M(0xb183b0), 0xf9400bf3u, false}, {M(0xb1845c), 0xf9400bf3u, false}};
constexpr uint32_t kPhotoChallenge = 778;
constexpr char kWrong[] = "10,000", kRight[] = "100,000";

struct Corrected {
    std::atomic<uint64_t> from{0};   // the game's text that `text` was made from
    char text[512];
};
Corrected g_challenge[2];

int hook_challenge_text(::Ctx* c, uint64_t, void* user) {
    if (static_cast<uint32_t>(c->x[19]) != kPhotoChallenge) return 0;
    Corrected& out = *static_cast<Corrected*>(user);
    const uint64_t from = c->x[0];
    if (!from) return 0;
    if (out.from.load(std::memory_order_acquire) != from) {
        char text[sizeof out.text - 1];   // room for the one character more
        size_t n = 0;
        while (n < sizeof text && guest::read(from + n, text[n]) && text[n]) ++n;
        if (n == sizeof text || !guest::ok(from + n, 1)) return 0;
        const char* const at = std::strstr(text, kWrong);
        if (!at) return 0;
        const size_t before = static_cast<size_t>(at - text);
        std::memcpy(out.text, text, before);
        std::memcpy(out.text + before, kRight, sizeof kRight - 1);
        std::memcpy(out.text + before + sizeof kRight - 1, at + sizeof kWrong - 1, n + 1 - before - (sizeof kWrong - 1));
        out.from.store(from, std::memory_order_release);
        NXLOG_I(kTag, "photo challenge %u: its text says %s now", kPhotoChallenge, kRight);
    }
    c->x[0] = reinterpret_cast<uint64_t>(out.text);
    return 0;
}

// ---------------------------------------------------------------- the Professor's Headpiece
// mov w23, #1, after the only bl to the take-off rule (0x2e2ce0): x23 = the wearer until then, [sp + 8] = u32 the player.
constexpr HookSite kTakeOffAnswer = {M(0x447fa0), 0x52800037u, false};
constexpr uint64_t kPlayerOnStack = 8;
constexpr uint64_t kIsVisitor = M(0x16f7c);        // (player) -> bit 0
constexpr uint64_t kCharacterOf = M(0x2a475c);     // (handle) -> the character's number, 0 if none
constexpr uint64_t kMapAllows = M(0xc5a80);        // () -> bit 0
constexpr uint64_t kHandle = 0x2a10, kKnowsPlayer = 0x2be0, kWorn = 0x2538;   // in the wearer
constexpr uint32_t kProfessor = 44, kProfessorsFlag = 172, kWornSlots = 7, kAccessories = 99;

std::atomic<uint32_t> g_take_off_last{~0u};

bool wears_something(uint64_t wearer) {
    for (uint32_t i = 0; i < kWornSlots; ++i) {
        uint8_t accessory = 0;
        if (guest::read(wearer + kWorn + i * 4, accessory) && accessory && accessory <= kAccessories) return true;
    }
    return false;
}

int hook_take_off(::Ctx* c, uint64_t, void*) {
    const uint64_t wearer = c->x[23];
    uint32_t player = 0;
    if (!guest::read(c->x[31] + kPlayerOnStack, player)) return 0;
    if (static_cast<uint16_t>(guest::call(c, g_base + kCharacterOf, wearer + kHandle)) != kProfessor || !wears_something(wearer)) return 0;
    const uint32_t may = c->x[0] & 1;
    uint8_t knows = 0;
    guest::read(wearer + kKnowsPlayer, knows);
    const uint32_t visitor = guest::call(c, g_base + kIsVisitor, player) & 1, map = guest::call(c, g_base + kMapAllows, 0) & 1,
                   flag = guest::call(c, g_base + layout::kFlagTest, kProfessorsFlag) & 1;
    const uint32_t now = may | visitor << 1 | map << 2 | flag << 3 | (knows & 1u) << 4;
    // Asked every frame somebody stands there: a line only when an answer changes.
    if (g_take_off_last.exchange(now, std::memory_order_relaxed) != now)
        NXLOG_I(kTag, "take off the Professor's accessory: the game says %s (visitor %u, map %u, story %u, met %u)", may ? "yes" : "no",
                visitor, map, flag, knows & 1u);
    if (!visitor) c->x[0] = 1;
    return 0;
}

// ---------------------------------------------------------------- the module
void install(const FeatureInstall& in) {
    g_base = in.base;
    g_pending_hooks = &in.hooks;
}

// Play mode's frame: main is loaded after install, so the first call checks the sites and adds the hooks.
void frame(bool, double, play::GameFrame*) {
    HookSet* const hooks = std::exchange(g_pending_hooks, nullptr);
    if (!hooks) return;
    const struct {
        const HookSite& at;
        SiteHookFn fn;
        void* user;
    } all[] = {{kPotPrompt, &hook_pot_prompt, nullptr},
               {kPotPressed, &hook_pot_pressed, nullptr},
               {kChallengeTexts[0], &hook_challenge_text, &g_challenge[0]},
               {kChallengeTexts[1], &hook_challenge_text, &g_challenge[1]},
               {kTakeOffAnswer, &hook_take_off, nullptr}};
    for (const auto& h : all) {
        uint32_t word = 0;
        if (site_ok(g_base, h.at, &word)) continue;
        NXLOG_W(kTag, "off: main+0x%llx is not the expected hook site (word %08x, expected %08x)%s",
                static_cast<unsigned long long>(h.at.site), word, h.at.word,
                site_missing_from_lift(h.at, word) ? ": the game needs Set up again" : "");
        return;
    }
    for (const auto& h : all) hooks->add_mid(g_base + h.at.site, h.fn, h.user);
    NXLOG_I(kTag, "ready (%zu mid hooks)", std::size(all));
}

void remove() {
    g_pending_hooks = nullptr;
    g_pot_logs = 0;
    g_take_off_last = ~0u;
    for (Corrected& t : g_challenge) t.from = 0;
}

}  // namespace

const Feature kGameFixesFeature = {.name = "game_fixes", .install = &install, .remove = &remove, .frame = &frame};

}  // namespace nxrt::games::pkp
