// SPDX-License-Identifier: GPL-3.0-or-later
// In-game Options, the tabs with pages (pkp_options_model.h PagedTab): Gameplay, Inventory, Cheats and Achievements. The switches are
// rows of [pkp] keys (pkp_options_rows.cpp); a button acts at once. None of these tabs is there in Vanilla Mode (pkp_options.cpp).
#include "core/pkp_settings.h"
#include "mods/pkp_battle.h"
#include "mods/pkp_finish_craft.h"
#include "mods/pkp_legendary.h"
#include "mods/pkp_skip_build.h"
#include "mods/pkp_undo.h"
#include "ui/pkp_options_model.h"
#include "ui/pkp_resident_finder.h"

namespace nxrt::games::pkp::options_detail {
namespace {

using settings::Key;

// Switched on, two rows say what they found in place of what they are for.
class WorldRows final : public StaticTab {
public:
    WorldRows() : StaticTab(kWorldRows) {}
    const char* desc(int i) const override {
        const char* found = nullptr;
        if (cur[i] && rows_[i].key == Key::LegendaryTracker) found = legendary::status();
        if (cur[i] && rows_[i].key == Key::ResidentFinder) found = resident_finder::status();
        return found ? found : StaticTab::desc(i);
    }
};

constexpr Action kWorldActions[] = {
    {"Undo Last Block", "Takes back the last block you placed or broke, up to ten. Its item goes to your bag or comes from it.", Key::UndoBlock,
     &undo::last_block, &undo::result_text},
    {"Start a Battle", "Starts a friendly match between the two residents nearest to you, within 10 blocks. Close the menus to watch.",
     Key::ResidentBattle, &battle::start, nullptr},
};
constexpr Action kCheatActions[] = {
    {"Finish Crafting Now", "Finishes every item-making job in progress within a moment. In Link Play for the host only. Needs the Cheats switch.",
     Key::Cheats, &finish_craft::finish_all, nullptr},
    {"Building Time Skip", "Skips the build time of buildings already started. In Link Play for the host only. Needs the Cheats switch.",
     Key::Cheats, &skip_build::finish_all, &skip_build::result_text},
};

constexpr Row kFinderSwitch[] = {
    key_row("Item Finder", "Pick an item below to see which boxes in this town hold it. It only reads.", Key::ItemFinder),
};
constexpr Row kMissingSwitch[] = {
    key_row("What's Missing", "A list of what your save still lacks, by name. It only reads.", Key::Missing),
};
constexpr Row kChecklistSwitch[] = {
    key_row("Daily Checklist", "Today's challenges, shop, stamp card, Dream Island and event. It only reads.", Key::DailyChecklist),
};

StaticTab g_playing{kGameplayRows}, g_looks{kLooksRows}, g_boxes{kInventoryRows}, g_save_cheats{kSaveCheatsRows};
StaticTab g_finder_switch{rows_of(kFinderSwitch)}, g_missing_switch{rows_of(kMissingSwitch)}, g_checklist_switch{rows_of(kChecklistSwitch)};
WorldRows g_world_rows;
ActionRows g_world_actions{kWorldActions}, g_cheat_actions{kCheatActions};
JoinedTab g_world{g_world_rows, g_world_actions}, g_items{g_save_cheats, g_cheat_actions}, g_finder{g_finder_switch, item_finder_tab()},
    g_missing{g_missing_switch, missing_tab()}, g_checklist{g_checklist_switch, checklist_tab()};

const PagedTab::Page kGameplayPages[] = {{"Playing", g_playing}, {"Camera, Look and Sound", g_looks}, {"World and Residents", g_world}};
const PagedTab::Page kInventoryPages[] = {{"Boxes and Crafting", g_boxes}, {"Item Editor", items_tab()}, {"Item Finder", g_finder}};
const PagedTab::Page kCheatPages[] = {{"Cheats", cheats_tab()}, {"Items and Building", g_items}};
const PagedTab::Page kProgressPages[] = {{"Achievements", achievements_tab()}, {"What's Missing", g_missing}, {"Daily Checklist", g_checklist}};
PagedTab g_gameplay{kGameplayPages}, g_inventory{kInventoryPages}, g_cheats{kCheatPages}, g_progress{kProgressPages};

}  // namespace

TabModel& gameplay_tab() { return g_gameplay; }
TabModel& inventory_tab() { return g_inventory; }
TabModel& all_cheats_tab() { return g_cheats; }
TabModel& progress_tab() { return g_progress; }

}  // namespace nxrt::games::pkp::options_detail
