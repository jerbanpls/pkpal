// SPDX-License-Identifier: GPL-3.0-or-later
// The cheats of the Cheats tab (pkp_cheats.h). No hooks: the buttons write the save in memory, which the game saves as its own.
//
// What they rely on (layout: pkp_layout.h):
//  * A world is loaded while the player manager holds the local player's character (aim::player_live). The save root is there at the title
//    too, so it does not tell.
//  * The Life Coins are one u32; the game's setter caps them at kMoneyMax, and so does add_coins.
//  * The ability PP is the first u16 of the player's skill record, and the u16 after it is its twin for another player's world, which is
//    left alone. Where the game keeps the maximum is not known, so the highest value seen is the target: the PP is read once per game frame.
//    It belongs to one save: when the save's own user id changes, another save was loaded and the watch starts again.
//  * The bag is read and written by pkp_item_edit.cpp only.
#include "ui/pkp_cheats.h"

#include <algorithm>
#include <array>

#include "core/pkp_guest.h"
#include "core/pkp_layout.h"
#include "core/pkp_settings.h"
#include "input/pkp_aim.h"
#include "nxrt/log.h"
#include "ui/pkp_item_edit.h"

namespace nxrt::games::pkp {
namespace {

constexpr const char* kTag = "pkp";
constexpr uint64_t kPP = layout::kSaveSkills + layout::kSkillPP;   // save root + : u16
constexpr uint16_t kPPPlausible = 10000;                           // a value above it (or 0) is not taken as the player's PP

struct State {
    uint64_t base = 0;
    bool on = false;   // [pkp] cheats, as the game started with it
    std::array<uint8_t, layout::kUserIdSize> owner{};   // the save most_pp belongs to
    uint16_t most_pp = 0;                               // the highest PP seen in it; 0: none yet
} g;

// Takes the save's PP into most_pp.
void watch_pp(uint64_t save) {
    std::array<uint8_t, layout::kUserIdSize> owner;
    uint16_t pp = 0;
    if (!guest::read(save + layout::kOwnUserId, owner) || !guest::read(save + kPP, pp)) return;
    if (owner != g.owner) {
        g.owner = owner;
        g.most_pp = 0;
    }
    if (pp <= kPPPlausible) g.most_pp = std::max(g.most_pp, pp);
}

void install(const FeatureInstall& in) {
    g.base = in.base;
    g.on = settings::get_bool(settings::Key::Cheats);
    if (g.on) NXLOG_I(kTag, "cheats: on (the Cheats tab of the Settings screen)");
}

void remove() { g = State{}; }

void game_frame(::Ctx*) {
    if (g.on && aim::player_live()) watch_pp(guest::deref(g.base + layout::kSaveRoot));
}

}  // namespace

namespace cheats {

const char* why_not(::Ctx* c) { return g.on ? not_own_world(c) : "Switch Cheats on, then start the game again."; }

const char* not_own_world(::Ctx* c) {
    if (!aim::player_live()) return "Load your save first.";
    const bool session = guest::call(c, g.base + layout::kIsOnline, 0) & 1;   // as host or visitor
    if (session || settings::get_str(settings::Key::WorldMode) != "off") return "This works in single-player only.";
    if (guest::call(c, g.base + layout::kCloudIsland, 0) & 1) return "Not on a Cloud Island.";   // it has a bag and records of its own
    return nullptr;
}

uint64_t own_save(::Ctx* c) { return c && !not_own_world(c) ? guest::deref(g.base + layout::kSaveRoot) : 0; }

uint64_t save(::Ctx* c, const char* what) {
    const char* why = why_not(c);
    const uint64_t root = why ? 0 : guest::deref(g.base + layout::kSaveRoot);
    if (!root) NXLOG_W(kTag, "cheats: %s refused (%s)", what, why ? why : "no save data");
    return root;
}

Result add_coins(::Ctx* c, uint32_t amount) {
    const uint64_t root = save(c, "Add Life Coins");
    uint32_t have = 0;
    if (!root || !guest::read(root + layout::kSaveMoney, have)) return Result::Refused;
    if (!amount || have >= layout::kMoneyMax) return Result::Nothing;
    const uint32_t now = have + std::min(amount, layout::kMoneyMax - have);
    guest::wr<uint32_t>(root + layout::kSaveMoney, now);
    NXLOG_I(kTag, "cheats: Life Coins %u -> %u", have, now);
    return Result::Done;
}

Result refill_pp(::Ctx* c) {
    const uint64_t root = save(c, "Refill ability PP");
    uint16_t have = 0;
    if (!root || !guest::read(root + kPP, have) || !guest::ok(root + layout::kOwnUserId, layout::kUserIdSize)) return Result::Refused;
    watch_pp(root);   // most_pp is this save's
    if (have >= g.most_pp) {
        NXLOG_I(kTag, "cheats: PP %u, already the highest seen (%u)", have, g.most_pp);
        return Result::Nothing;
    }
    guest::wr<uint16_t>(root + kPP, g.most_pp);
    NXLOG_I(kTag, "cheats: PP %u -> %u", have, g.most_pp);
    return Result::Done;
}

Result fill_stacks(::Ctx* c) {
    if (!save(c, "Fill bag stacks")) return Result::Refused;
    const item_edit::Bag bag = item_edit::read_bag(c);
    if (!bag.max_stack) {
        NXLOG_W(kTag, "cheats: Fill bag stacks refused (%s)", bag.why);
        return Result::Refused;
    }
    size_t raised = 0;
    for (const item_edit::Stack& s : bag.stacks)
        if (s.count < bag.max_stack && item_edit::set_count(c, s, bag.max_stack)) ++raised;   // logs the slot's count, before and after
    NXLOG_I(kTag, "cheats: %zu of %zu bag stacks raised to %u", raised, bag.stacks.size(), bag.max_stack);
    return raised ? Result::Done : Result::Nothing;
}

}  // namespace cheats

const Feature kCheatsFeature = {.name = "cheats", .install = &install, .remove = &remove, .game_frame = &game_frame};

}  // namespace nxrt::games::pkp
