// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKP2NX contributors
// Pokedex Teleport (Key::DexTeleport): Minus on an open Pokedex entry asks for the resident it shows, and once every screen
// is closed the player stands beside it. The prompt in the entry's key guide is the notice: it says when the way is ready, or why not.
// The screen's side (page_frame and the key guide client) only leaves requests; the game's frame looks for the resident and moves.
// The prompt borrows the game's own "Search" key guide, as the pause menu's Save prompt does: the entry's sets do not hold it.
#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <iterator>

#include "core/pkp_frame_time.h"
#include "core/pkp_guest.h"
#include "core/pkp_layout.h"
#include "core/pkp_settings.h"
#include "nxrt/input_source.h"
#include "nxrt/log.h"
#include "ui/pkp_dex_resident.h"
#include "ui/pkp_key_guide.h"

namespace nxrt::games::pkp {
extern const Feature kDexTeleportFeature;
namespace {
using guest::rd;
using guest::wr;

constexpr const char* kTag = "pkp";
constexpr uint64_t kMinus = 1ull << 11;
constexpr uint16_t kPromptGuide = 158, kMinusGuide = 90;   // Search, whose part is ours here; Save & Quit, whose button is Minus
constexpr uint32_t kPageSets[] = {0x03, 0x33, 0x35, 0x78};  // the entry page's sets (main + 0x294c300, read at 0x10a6db8)
constexpr uint32_t kCancel = 0xffff;                        // a request: forget the last one
constexpr uint32_t kPageGap = 2;                            // frames
constexpr float kQuiet = 0.5f;                              // seconds
constexpr int kReach = 3;                                   // cells around the resident

enum Label : int { kGo, kReady, kMissing, kIndoors, kPlayerIndoors, kNoPlace, kOnline };
constexpr const char* kLabels[] = {"Go There", "Close the Menu to Go", "Not Here Right Now", "Is Indoors", "You Are Indoors", "No Safe Place Beside It",
                                   "Not in Link Play"};

struct State {
    uint64_t base = 0;
    std::atomic<uint32_t> tick{0};
    std::atomic<uint32_t> ask{0};      // a creature, or kCancel; the game's frame takes it
    std::atomic<int> label{kGo};
    // the screen's side
    uint64_t widget = 0, prev = 0, page = 0;
    uint32_t set = 0, page_tick = 0;
    uint16_t creature = 0;
    int shown = -1, asked = -1;        // the label on the screen, the label the widget was last filled for
    bool added[std::size(kPageSets)] = {};
    // the game's side
    uint32_t go = 0;
    FrameTime time;
    float quiet = 0;                   // seconds every screen is closed
    uint8_t stage = 0;
} g;

bool on() { return settings::live_bool(settings::Key::DexTeleport); }
bool page_open() { return g.page_tick && g.tick.load() - g.page_tick <= kPageGap; }
bool minus_free(uint64_t page) { return dex_resident::entry_tab(page) != layout::kDexTabLikes; }   // that tab has a use of its own for it

// ---- the entry page ----

// Our key guide is in the set while an entry is open on a tab that leaves Minus to us, and out of it for every other screen.
void set_taken(::Ctx* c, uint64_t widget, uint32_t set) {
    if (widget == g.widget) g.widget = 0;
    const auto* at = std::find(std::begin(kPageSets), std::end(kPageSets), set);
    if (at == std::end(kPageSets)) return;
    bool& added = g.added[at - kPageSets];
    const bool want = on() && page_open() && minus_free(g.page);
    g.widget = widget, g.set = set, g.shown = -1;
    if (!want) g.asked = -1;      // an entry that opens takes its set before its first frame: page_frame then fills it again
    if (!want && !added) return;
    const uint64_t ids = key_guide::set_ids(c, set);
    if (!ids) return;
    const auto id = [&](int i) { return rd<uint16_t>(ids + 2 * i); };
    int slot = 0;
    while (slot < key_guide::kSetSlots && id(slot) != 0 && !(added && id(slot) == kPromptGuide)) ++slot;
    if (slot == key_guide::kSetSlots) {
        if (want) NXLOG_W(kTag, "pokedex teleport: key guide set %u is full, no prompt", set);
        return;
    }
    wr<uint16_t>(ids + 2 * slot, want ? kPromptGuide : 0);   // ours is always the last one
    added = want;
}

void part_filled(::Ctx* c, const key_guide::Part& p) {
    if (!g.widget || p.widget != g.widget || !page_open() || p.row != key_guide::guide_row(c, kPromptGuide)) return;
    key_guide::Record minus;
    if (key_guide::record(key_guide::guide_row(c, kMinusGuide), &minus)) key_guide::set_icon(c, p, minus.action);
    g.shown = g.label.load();
    key_guide::set_text(c, p, kLabels[g.shown]);
}

int page_frame(::Ctx* c, uint64_t, void*) {
    const uint64_t page = c->x[0];
    const uint64_t buttons = hid::sampled_buttons(), pressed = buttons & ~g.prev;
    g.prev = buttons;
    const uint16_t creature = on() ? dex_resident::entry_creature(page) : 0;
    if (!creature) return 0;
    if (!page_open() || creature != g.creature) {
        g.creature = creature;
        g.label = kGo;
        g.ask = kCancel;
    }
    g.page = page;
    g.page_tick = std::max(g.tick.load(), 1u);
    if (!key_guide::shows(g.widget, g.set) || !minus_free(page)) return 0;
    if (pressed & kMinus && g.shown >= 0) g.ask = creature;
    const int label = g.label.load();
    if (g.shown != label && g.asked != label) {
        g.asked = label;
        key_guide::take_set(c, g.widget, g.set);
    }
    return 0;
}

// ---- the game's frame ----

struct Cell { int x, y, z; };
int cell_of(float v) { return static_cast<int>((v + 102400.0f) / 100.0f); }   // as the game does it (0x2ed714)

// A cell the player can stand in: floor below, two free cells, no water. The game's own test for a resident's place (0x2ed78c), and more.
bool stands(::Ctx* c, int x, int y, int z) {
    if (x < 0 || x > 2047 || z < 0 || z > 2047 || y < 1 || y > 126) return false;
    const auto is = [&](uint64_t fn, int at) { return (guest::call(c, g.base + fn, x, at, z) & 1) != 0; };
    return is(layout::kCellSolid, y - 1) && is(layout::kCellRoom, y) && is(layout::kCellDry, y - 1) && is(layout::kCellDry, y);
}

bool beside(::Ctx* c, const float* pos, Cell* out) {
    const int x = cell_of(pos[0]), z = cell_of(pos[2]), y = static_cast<int>((pos[1] + 1.0f) / 100.0f);
    for (int r = 1; r <= kReach; ++r)
        for (int dz = -r; dz <= r; ++dz)
            for (int dx = -r; dx <= r; ++dx) {
                if (std::max(std::abs(dx), std::abs(dz)) != r) continue;
                for (int dy : {0, 1, -1})
                    if (stands(c, x + dx, y + dy, z + dz)) {
                        *out = {x + dx, y + dy, z + dz};
                        return true;
                    }
            }
    return false;
}

// Where to stand beside a resident that shows this creature: kReady and the cell, or why not.
Label find_place(::Ctx* c, uint32_t creature, Cell* out) {
    const dex_resident::Town town = dex_resident::town(c, g.base, &g.stage);
    if (town != dex_resident::Town::Ready) return town == dex_resident::Town::Online ? kOnline : kMissing;
    if (rd<uint32_t>(guest::deref(g.base + layout::kWorld) + layout::kWorldRoom) != 0) return kPlayerIndoors;
    Label why = kMissing;
    dex_resident::Place at;
    for (uint32_t slot = 0; dex_resident::next(c, g.base, creature, &slot, &at);) {
        if (!at.indoors && beside(c, at.pos, out)) return kReady;
        why = at.indoors ? kIndoors : kNoPlace;
    }
    return why;
}

void warp(::Ctx* c, uint64_t player, const Cell& to) {
    const uint64_t sp = guest::scratch(c), at = sp + 0x10;
    const float pos[4] = {to.x * 100 - 102350.0f, to.y * 100.0f, to.z * 100 - 102350.0f, 1.0f};
    wr<uint64_t>(sp, 0), wr<uint64_t>(sp + 8, 0);   // the two arguments on the stack
    std::memcpy(reinterpret_cast<void*>(at), pos, sizeof pos);
    guest::call_n<8>(c, g.base + layout::kWarpPlayer, {player, at, 0, 1, 1, 1, 0, 0}, sp);   // as an arrival in town does (0x5f74c)
}

void frame(::Ctx* c) {
    ++g.tick;
    const float passed = g.time.step();
    Cell to{};
    if (const uint32_t ask = g.ask.exchange(0)) {
        g.go = 0;
        if (ask != kCancel) {
            const Label found = find_place(c, ask, &to);
            g.label = found;
            if (found == kReady) g.go = ask, g.quiet = 0;
            NXLOG_I(kTag, "pokedex teleport: creature %u asked for: %s", ask, kLabels[found]);
        }
    }
    if (!g.go) return;
    const uint64_t ui = guest::deref(g.base + layout::kUiOwner), screens = ui ? guest::deref(ui + layout::kUiStacks) : 0;
    const uint64_t pm = guest::deref(g.base + layout::kPlayerManager), player = pm ? guest::deref(pm + layout::kManagerPlayer) : 0;
    const bool busy = !screens || rd<uint64_t>(screens + 8) != 0 || !player || (rd<uint8_t>(player + layout::kInputLock) & layout::kInputLockBit);
    if (busy) g.quiet = 0;
    if (busy || (g.quiet += passed) < kQuiet) return;
    const uint32_t creature = g.go;
    const uint8_t stage = g.stage;
    g.go = 0;
    const Label found = on() ? find_place(c, creature, &to) : kMissing;   // it may have walked on
    if (found != kReady || g.stage != stage) {
        NXLOG_I(kTag, "pokedex teleport: creature %u: not moved: %s", creature, found == kReady ? "another town" : kLabels[found]);
        return;
    }
    NXLOG_I(kTag, "pokedex teleport: creature %u: moved to cell %d %d %d", creature, to.x, to.y, to.z);
    warp(c, player, to);
}

void install(const FeatureInstall& in) {
    g.base = in.base;
    if (!in.hooks.add_entry(g.base + layout::kDexPageFrame, &page_frame)) {
        NXLOG_W(kTag, "pokedex teleport: off, the hook was refused");
        return;
    }
    key_guide::add({.name = "pokedex teleport", .set_taken = &set_taken, .part_filled = &part_filled});
}
}  // namespace

const Feature kDexTeleportFeature = {.name = "dex_teleport", .install = &install, .game_frame = &frame};
}  // namespace nxrt::games::pkp
