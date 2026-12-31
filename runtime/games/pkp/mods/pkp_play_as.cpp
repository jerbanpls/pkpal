// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKP2NX contributors
//
// Play as a Resident (Key::PlayAs): the player takes the look of the resident that stood nearest when it was switched on.
//
// The game (main 3.0.0) has one way to change the player's body, used by its own transform moves, and it takes any character number:
//  * 0x320350 (kFormRequestWrite) files a request at player + 0x3998: + 0x10 the number, + 0x12 the action to start with. The player's
//    update (0x329ea0) then builds the new body in place (0x320f20) and clears the request (0x321a40). Offline nothing else is asked.
//  * The body's builder (0x28ef00) loads model, voice, and collision of whatever number the player has now, and counts its uses. The
//    motions are the one thing it does not load for a player: residents ask for theirs with their own id (0x98d300), so this does too,
//    waits for them (0x98cf84). Loading a town, or a Link Play room, unloads all motions and sets all counts to 0 (0x98b0e0, 0x98a860,
//    called by 0xc0100 and 0xc5f14): from then on ours have to be asked for again. Giving one back (0x98d620) after that took it from a
//    resident that played it, and the game stopped (0x238b244 reads the motion's data, which is null). So
//    nothing is given back; the next town does that. Until then at most kMostHeld residents are chosen.
//  * While a screen is open (the menu, the bag, a talk) nothing is asked: the game never changes the body then.
//  * 0x3205e0 (slot 0x4d8) says if the form may change now: standing or walking, no event, body complete. Slot 0x240 is the kind of
//    place where the game itself turns a player back at once (0x32a5d4).
//  * A talk or an event turns the player back itself (0x4a2f68), and a new town starts with the human body (0x2b1460).
// The number is not in the save. One thing about a form is: the move that made it costs power while it lasts (0x32360c), so that is
// skipped for ours. Most tools need the human body: their button gives it back, and the look returns after a quiet moment, but
// not while something is in the hand: the change would put it away.
// A comes first to the game: it offers talks to a resident's body too, and loses the press when the body changes in the same moment (seen
// in play). Only when nothing has come of it after kAskTime does A give the human body back.
#include "mods/pkp_play_as.h"

#include "core/pkp_frame_time.h"
#include "core/pkp_guest.h"
#include "core/pkp_layout.h"
#include "core/pkp_settings.h"
#include "nxrt/input_source.h"
#include "nxrt/log.h"

#include <bitset>

namespace nxrt::games::pkp {
namespace {
using guest::rd;

constexpr const char* kTag = "pkp";
constexpr uint64_t kPowerDrain = M(0x32360c);        // (player, s0 seconds): bit 0: power was taken, so none comes back this frame
constexpr uint64_t kMotionsRequest = M(0x98d300), kMotionsLoaded = M(0x98cf84);   // (packs, resident id)
constexpr uint64_t kMotionsClear[] = {M(0x98b0e0), M(0x98a860)};   // (packs): every count to 0, all unloaded
constexpr uint64_t kMayChange = 0x4d8;               // player's virtual: bit 0
constexpr uint64_t kRequestNumber = 0x10, kRequestScene = 0x16;   // request: u16 number, 0 none; u8 an event holds the form
constexpr uint64_t kResidentNumber = 0x3bfc, kResidentId = 0x3c68;   // resident: u16 (slot 0x1d0, 0x2ce7dc), u16 (as 0x28ef00 passes it)
constexpr uint64_t kBody = 0x19d0, kBodyFlags = 0x22, kBuildFlags = 0x2606;   // body complete: flags bit 1 and build flags bit 7
constexpr uint64_t kHandOut = 0x6927;                // player: u8, food or a material is in the hand (0x305abc)
constexpr uint16_t kHuman = 1, kIdMax = 0x3ff;       // 0x28efb8
constexpr uint16_t kOwnForms[] = {kHuman, 0x46, 0x1f, 0x99, 0xce, 0x128};   // those the game gives the player: they come with moves
constexpr uint64_t kAsk = 1ull << 0, kTools = 1ull << 1 | 1ull << 3 | 1ull << 8 | 1ull << 9;   // A; B, Y, ZL, ZR
constexpr size_t kMostHeld = 8;
constexpr float kAskTime = 1.0f, kQuiet = 6.0f, kBuildLimit = 10.0f;   // seconds

struct State {
    uint64_t base = 0;
    uint16_t number = 0, id = 0;   // the chosen resident
    std::bitset<kIdMax + 1> held;  // the residents whose motions are loaded for the player
    FrameTime time;
    float quiet = 0;               // seconds without a work button
    float worn = 0;                // seconds in its body
    float asked = 0;               // seconds since A was pressed in it
    bool back = false;             // the human body is wanted
    bool ready = false, told = false;
} g;

uint64_t packs() { return rd<uint64_t>(g.base + layout::kMotionPackMgr) + layout::kMotionPacks; }

void ask(::Ctx* c, uint64_t player, uint16_t number) {
    const bool human = number == kHuman;
    const uint64_t sp = guest::scratch(c);
    for (uint64_t i = 0; i < 3; ++i) guest::wr<uint64_t>(sp + i * 8, 0);
    // Human: as the game's own return (0x32a874). A resident: no special action, its motions may not have one.
    guest::call_n<8>(c, g.base + layout::kFormRequestWrite,
                     {player + layout::kFormRequest, number, human ? 0ull : 1ull, 0, 0, human ? 0ull : layout::kActionGround, 0, 0}, sp);
    NXLOG_I(kTag, "play as: %s, number %u", human ? "human again" : "resident", number);
}

void choose(::Ctx* c, uint64_t manager, uint64_t player) {
    float best = 0;
    for (uint64_t i = 0; i < layout::kManagerKind2Count; ++i) {
        const uint64_t r = rd<uint64_t>(manager + layout::kManagerKind2 + i * 8);
        if (!r) continue;
        const uint16_t number = rd<uint16_t>(r + kResidentNumber), id = rd<uint16_t>(r + kResidentId);
        bool fits = number != 0 && number <= layout::kFormMax && id != 0 && id <= kIdMax;
        for (uint16_t own : kOwnForms) fits &= number != own;
        if (!fits || (g.held.count() >= kMostHeld && !g.held[id])) continue;
        float distance = 0;
        for (uint64_t axis = 0; axis < 12; axis += 4) {
            const float d = rd<float>(r + layout::kPosition + axis) - rd<float>(player + layout::kPosition + axis);
            distance += d * d;
        }
        if (g.number && distance >= best) continue;
        best = distance, g.number = number, g.id = id;
    }
    if (g.number) {
        NXLOG_I(kTag, "play as: chose resident %u, number %u", g.id, g.number);
    } else if (!g.told) {
        NXLOG_I(kTag, "play as: no resident here");
        g.told = true;
    }
}

bool holds(uint64_t player) {
    return rd<uint8_t>(player + kHandOut) || rd<uint32_t>(player + layout::kPressState) == layout::kPressStatePlacing;
}

bool screen_open() {
    const uint64_t ui = guest::deref(g.base + layout::kUiOwner), screens = ui ? guest::deref(ui + layout::kUiStacks) : 0;
    return !screens || rd<uint64_t>(screens + 8);
}

bool complete(uint64_t player) {
    const uint64_t body = rd<uint64_t>(player + kBody);
    return body && rd<uint8_t>(body + kBodyFlags) & 2 && rd<uint8_t>(player + kBuildFlags) & 0x80;
}

void frame(::Ctx* c) {
    if (!g.ready) return;
    const bool wanted = settings::live_bool(settings::Key::PlayAs);
    if (!wanted) g.told = false;
    if (!wanted && !g.number) return;
    const uint64_t manager = guest::deref(g.base + layout::kPlayerManager);
    const uint64_t player = manager ? rd<uint64_t>(manager + layout::kManagerPlayer) : 0;
    if (!player || rd<uint64_t>(player) != g.base + layout::kPlayerVtable) return;
    if (screen_open()) return;
    const bool on = wanted && !(guest::call(c, g.base + layout::kIsOnline, 0) & 1);
    const uint64_t buttons = hid::sampled_buttons();
    const float passed = g.time.step();
    g.quiet = buttons & (kAsk | kTools) ? 0 : g.quiet + passed;
    const uint16_t now = rd<uint16_t>(player + layout::kPlayerForm);
    const uint64_t request = player + layout::kFormRequest;
    const bool busy = rd<uint16_t>(request + kRequestNumber) || rd<uint8_t>(request + kRequestScene);

    if (g.number && now == g.number) {
        g.worn += passed;
        if (g.asked > 0 || buttons & kAsk) g.asked += passed;
        g.back |= buttons & kTools || g.asked > kAskTime || !on;
        if (g.back && !busy && (complete(player) || g.worn >= kBuildLimit)) ask(c, player, kHuman);
        return;
    }
    if (g.worn > 0 || !complete(player)) g.quiet = 0;   // the quiet time starts with the complete human body
    g.worn = g.asked = 0, g.back = false;
    if (now != kHuman || busy) return;
    if (!on) {
        g.number = 0;
        return;
    }
    const uint64_t slots = rd<uint64_t>(player);
    if (g.quiet < kQuiet || holds(player) || !(guest::call(c, rd<uint64_t>(slots + kMayChange), player) & 1) ||
        guest::call(c, rd<uint64_t>(slots + layout::kPlayerInZone), player) & 0xff)
        return;
    if (!g.number) choose(c, manager, player);
    if (!g.number) return;
    if (!g.held[g.id]) {
        guest::call(c, g.base + kMotionsRequest, packs(), g.id);
        g.held.set(g.id);
        NXLOG_I(kTag, "play as: motions of resident %u asked for, %u held", g.id, static_cast<unsigned>(g.held.count()));
    } else if (guest::call(c, g.base + kMotionsLoaded, packs(), g.id) & 1) ask(c, player, g.number);
}

int hook_power(::Ctx* c, uint64_t, void*) {
    if (!g.number || rd<uint16_t>(c->x[0] + layout::kPlayerForm) != g.number) return 0;
    c->x[0] = 0;
    return 1;
}

int hook_clear(::Ctx*, uint64_t, void*) {
    if (g.held.any()) NXLOG_I(kTag, "play as: the game unloads all motions, %u of ours", static_cast<unsigned>(g.held.count()));
    g.held.reset();
    return 0;
}

// Only on game 3.0.0: the places were not looked up in 2.0.1a.
void install(const FeatureInstall& in) {
    g.base = in.base;
    g.ready = in.hooks.add_entry(in.base + kPowerDrain, &hook_power) != 0;
    for (uint64_t clear : kMotionsClear) g.ready = in.hooks.add_entry(in.base + clear, &hook_clear) != 0 && g.ready;
    if (!g.ready) NXLOG_W(kTag, "play as: off, a hook was refused");
}

}  // namespace

const Feature kPlayAsFeature = {.name = "play_as", .install = &install, .game_frame = &frame};

}  // namespace nxrt::games::pkp
