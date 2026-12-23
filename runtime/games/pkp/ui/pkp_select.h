// SPDX-License-Identifier: GPL-3.0-or-later
// Game layer: direct selection (pkp_select.cpp). A menu's selection is set to a given entry by the game's own functions, in the
// game-frame tick, instead of d-pad presses. The main thread asks (request) and polls; the tick runs the one pending request, checks
// the top screen, the pointers, the index and the screen's state first (any failure refuses with no game call), then reads the
// game's own selection back: Done only when it is the index asked.
#pragma once
#include <cstdint>

#include "ui/pkp_screens.h"

struct Ctx;

namespace nxrt::games::pkp::select {

// Selector: a selector of the top screen (the bag: selector 0, index = the selector's index, 0..39 with the handy bag row at the
// end; Requests: selector 0, the cards; DLC: selector 0 a tile of the tile row, selector 1 the column, 1 / 2 its two buttons). HudPouch: the world HUD's handy bag row, index 0..9, screen None. MainMenu: node index of the main menu. Choice: the talk
// window's choice list, index = its selector's index (Yes / No: 0 / 1). Selector on the Pokedex, Tips and Settings: selector 0 the shown child list's cursor
// (shown_list: the Pokedex list or the Habitat Dex grid, index = entry; the Tips topics; the Settings rows), selector 1 the Pokedex's
// category tabs. Selector on the PC: selector 0 the row (0 top, 1 bottom), selector 1 + row, index = the column.
enum class Family { Selector, HudPouch, MainMenu, Choice };
// first_row: a child list built again (it starts at its first row) also gets this first row in view back; -1: it scrolls no more than
// the selection needs.
struct Target { Family family; screens::Kind screen; int selector; int index; int first_row = -1; };
enum class Result { Pending, Done, Refused };
const char* family_name(Family f);   // "selector", "hud_pouch", "main_menu", "choice" (the logs)

uint32_t request(const Target& t);   // main thread; a ticket (never 0); a new request replaces a pending one (that one polls Refused)
Result poll(uint32_t ticket);        // main thread; the last 8 tickets run keep their result
void cancel(uint32_t ticket);        // main thread: the ticket, while still pending, is never run (it polls Refused)
void cancel_pending();               // main thread: the pending request, whoever asked it, is never run (it polls Refused)
// Game-frame tick: the world HUD's selected handy bag slot 0..9 (the save data's selected slot), -1 when it is no handy bag slot or
// nothing is readable. The main thread reads it through ui/pkp_touch_map.h Snapshot.
int hud_slot(uint64_t base);
// The child lists a screen shows (layout::kDexList and the others beside it): the Pokedex list, the Habitat Dex grid, a Pokedex entry
// page's tabs (all three on the Pokedex screen), the Tips topics, the Settings rows. Their selector 0 is the cursor.
enum class List { None, Dex, Habitat, DexPage, Tips, Settings, Challenges, Shop, HabitatDetails, PcItems };
const char* list_name(List l);
// Game-frame tick: the top screen's shown child list (state showing or shown) and which it is (*which; None and 0 when it shows none).
uint64_t shown_list(::Ctx* c, uint64_t base, const screens::Top& top, List* which);
// Game-frame tick only (Feature::game_frame): runs the pending request, logs under "touch" ("asked" the tick count when it was asked,
// "done" the tick that ran it).
void tick(::Ctx* c, uint64_t base);

}  // namespace nxrt::games::pkp::select
