// SPDX-License-Identifier: GPL-3.0-or-later
// Cheaters Chest (Key::CheatersChest): a big storage box from the shop whose items follow the player to every town.
//
// Ordinary boxes keep their items in the town's store. The chest opens a container type that no placed object uses (kType). Two numbers
// of the game's container tables give that type kSlots slots at the end of the store all towns share; they are the last slots of the
// second player's Lost & Found, which the game fills from the front (600 stacks). The box itself stays empty, so a pick-up spills nothing.
//
// How the chest is known: a third paint color (kMark) in the item's word. The box's model has two painted parts, so nothing shows, and
// the game itself carries the number along: bag, placed part, bag again.
//
// Hook sites (3.0.0 main offsets):
//   shop_give     main+0xf7e380, mid: the item a shop entry (w20) gives lies at x29 - 0x10; ours gets the mark
//   screen_setup  main+0x1109b1c, entry: (screen, w1 kind, x2 params: +0xa0 u8 container type, +0xac u16 index)
//   page_count    main+0x1103c24, entry: (panel) -> pages; the game's own answer stops at 4
//   panel_init    main+0x1103318, entry: (panel), draws the frame by type: the big box's for ours
//
// Off: the shop row is as the game has it and the chest is an ordinary box of the town, empty at first. Its items stay in the save for
// when it is on again; what is put in while it is off stays with the box in that town, and shows only while it is off.
// Link Play: off as well (host and visitor), the store is the player's own.
#include "mods/pkp_cheaters_chest.h"

#include <cstring>

#include "core/pkp_guest.h"
#include "core/pkp_layout.h"
#include "core/pkp_parts.h"
#include "core/pkp_settings.h"
#include "nxrt/hooks.h"
#include "nxrt/log.h"
#include "nxrt/memory.h"

namespace nxrt::games::pkp {
namespace {
using guest::call;
using guest::ok;
using guest::rd;
using guest::wr;

constexpr const char* kTag = "chest";

constexpr uint64_t kShopGive = M(0xf7e380), kScreenSetup = M(0x1109b1c), kPageCount = M(0x1103c24), kPanelInit = M(0x1103318);

constexpr uint8_t kType = 8, kBigBox = 2;
constexpr uint16_t kSlots = kChestSlots, kFirst = kChestFirst, kPages = 6;   // 20 slots a page
constexpr uint64_t kPanelType = 0xc1, kParamType = 0xa0, kParamIndex = 0xac;

// Shop table: rows of kRowBytes; per entry eight bytes in the save, +1 bit 1 bought once, +2 what is left to buy, +6 (u16) the row's stock
// when the game filled them, kNeverSold for a row without a place in the shop.
constexpr uint64_t kShopTable = 0x10 + 0x4b * 8, kShopSave = 0x6c3918;
constexpr uint32_t kEntry = 1794, kPrice = 500, kBoxItem = 2067, kRowBytes = 36;
constexpr uint8_t kRow[kRowBytes] = {   // as the game's own big storage box (row 1757), in the first town's goods, without a condition
    kPrice & 255, kPrice >> 8, 0, 0, 0xd3, 7, 0, 0, kBoxItem & 255, kBoxItem >> 8, 1, 0, kPrice & 255, kPrice >> 8, 1, 0,
    0, 0, 255, 255, 255, 255, 255, 255, 255, 255, 0, 0, 1, 0, 0, 1, 1, 1, 1, 0};
constexpr uint16_t kUnusedNumber = 9999, kNeverSold = 0xffff;
constexpr uint8_t kBoughtOnce = 2;
constexpr uint64_t kGoodsOpen = 0x17e4a + 10;   // challenge manager: u8, the first town's goods are open

// The third color: bits 26..30 of an item's word, bits 14..18 of a placed part's last word.
constexpr uint32_t kMark = 21, kItemShift = 26, kPartShift = 14, kColorMask = 31;

struct State {
    uint64_t base = 0, row = 0;
    uint8_t row_was[kRowBytes] = {};
    uint32_t tick = 0;
    bool ready = false, in_init = false, on = false;
} g;

bool active(::Ctx* c) {
    return g.ready && settings::live_bool(settings::Key::CheatersChest) &&
           !(call(c, g.base + layout::kIsOnline, 0) & 1);
}

int hook_shop_give(::Ctx* c, uint64_t, void*) {
    if (static_cast<uint16_t>(c->x[20]) != kEntry || !g.on) return 0;
    const uint64_t word = c->x[29] - 8;
    const uint32_t item = rd<uint32_t>(word);
    if ((item & 0x1fff) != kBoxItem) return 0;
    wr<uint32_t>(word, (item & ~(kColorMask << kItemShift)) | kMark << kItemShift);
    NXLOG_I(kTag, "bought");
    return 0;
}

// The third color of the part placed at a cell, 0 when there is none.
uint32_t part_mark(::Ctx* c, uint32_t x, uint32_t y, uint32_t z) {
    const uint64_t part = parts::record_at(c, g.base, x, y, z);
    return part ? rd<uint32_t>(part + 12) >> kPartShift & kColorMask : 0;
}

int hook_screen_setup(::Ctx* c, uint64_t, void*) {
    const uint64_t p = c->x[2];
    if (!g.on || !ok(p, kParamIndex + 2) || rd<uint8_t>(p + kParamType) != kBigBox) return 0;
    const uint32_t index = rd<uint16_t>(p + kParamIndex);
    const uint64_t root = guest::deref(g.base + layout::kSaveRoot);
    const uint32_t at = rd<uint16_t>(g.base + layout::kCabinetBases + kBigBox * 2) + index;
    if (!root || at >= layout::kCabinetRecordCount) return 0;
    const uint64_t r = root + layout::kCabinetRecords + at * layout::kCabinetRecordSize;
    const uint32_t x = rd<uint16_t>(r + layout::kCabinetCellX), y = rd<uint16_t>(r + layout::kCabinetCellY), z = rd<uint16_t>(r + layout::kCabinetCellZ);
    const uint32_t mark = part_mark(c, x, y, z);
    NXLOG_I(kTag, "big box %u at %u %u %u: third color %u", index, x, y, z, mark);
    if (mark != kMark || !active(c)) return 0;
    wr<uint8_t>(p + kParamType, kType);
    wr<uint16_t>(p + kParamIndex, 0);
    return 0;
}

int hook_page_count(::Ctx* c, uint64_t, void*) {
    if (rd<uint8_t>(c->x[0] + kPanelType) != kType) return 0;
    c->x[0] = kPages;
    return 1;
}

int hook_panel_init(::Ctx* c, uint64_t, void*) {
    const uint64_t panel = c->x[0];
    if (g.in_init || rd<uint8_t>(panel + kPanelType) != kType) return 0;
    g.in_init = true;
    wr<uint8_t>(panel + kPanelType, kBigBox);
    const uint64_t r = call(c, g.base + kPanelInit, panel);
    wr<uint8_t>(panel + kPanelType, kType);
    g.in_init = false;
    c->x[0] = r;
    return 1;
}

// One u16 of main's constants, which are write protected once the game is loaded. False when the game has another value there.
bool set_constant(uint64_t at, uint16_t was, uint16_t to) {
    uint16_t v = 0;
    if (!guest::read(at, v) || v != was) return false;
    const uint64_t page = at & ~(mem::kPage - 1);
    if (!mem::protect(page, mem::kPage, mem::Prot::RW)) return false;
    wr<uint16_t>(at, to);
    mem::protect(page, mem::kPage, mem::Prot::R);
    return true;
}

constexpr uint16_t kWasSlots = 60, kWasFirst = 20;
uint64_t slots_at() { return g.base + layout::kContainerSlotCounts + kType * 2; }
uint64_t first_at() { return g.base + layout::kContainerSlotBases + kType * 2; }

// The first frame: main is loaded only after install.
bool set_table() {
    if (set_constant(slots_at(), kWasSlots, kSlots) && set_constant(first_at(), kWasFirst, kFirst)) return true;
    NXLOG_W(kTag, "the game's box table is not the one of 3.0.0: off");
    set_constant(slots_at(), kSlots, kWasSlots);
    return g.ready = false;
}

bool find_row(::Ctx* c) {
    if (g.row) return true;
    const uint64_t mgr = guest::deref(g.base + layout::kTables), table = mgr ? guest::deref(mgr + kShopTable) : 0;
    const uint64_t e = table ? guest::table_lookup<2>(c, table, kEntry) : 0, row = e ? guest::deref(e + 8) : 0;
    if (!row || !ok(row, kRowBytes)) return false;
    if (rd<uint16_t>(row + 8) || rd<uint16_t>(row + 4) != kUnusedNumber) {
        NXLOG_W(kTag, "shop entry %u is in use: off", kEntry);
        g.ready = false;
        return false;
    }
    std::memcpy(g.row_was, reinterpret_cast<const void*>(row), kRowBytes);
    g.row = row;
    return true;
}

// Twice a second: the shop row follows the switch; on, an entry the save has never sold gets one in stock.
void frame(::Ctx* c) {
    if (!g.ready || (!g.tick && !set_table()) || ++g.tick % 30) return;
    const bool on = active(c);
    if (on != g.on) {
        if (!find_row(c)) return;
        std::memcpy(reinterpret_cast<void*>(g.row), on ? kRow : g.row_was, kRowBytes);
        g.on = on;
        NXLOG_I(kTag, "%s", on ? "on" : "off");
    }
    if (!on) return;
    const uint64_t root = guest::deref(g.base + layout::kSaveRoot), goods = guest::deref(g.base + layout::kChallengeManager) + kGoodsOpen;
    if (!root || !ok(goods, 1) || !rd<uint8_t>(goods)) return;   // no save is loaded, or the shop is not open yet
    const uint64_t left = root + kShopSave + kEntry * 8;
    if (rd<uint16_t>(left + 6) != kNeverSold || rd<uint8_t>(left + 1) & kBoughtOnce) return;
    wr<uint8_t>(left + 2, 1);
    wr<uint16_t>(left + 6, 1);
    NXLOG_I(kTag, "one in stock");
}

void restore() {
    if (!g.base) return;
    set_constant(slots_at(), kSlots, kWasSlots);
    set_constant(first_at(), kFirst, kWasFirst);
    g = {};
}

void install(const FeatureInstall& in) {
    g.base = in.base;
    g.ready = in.hooks.add_mid(g.base + kShopGive, &hook_shop_give) && in.hooks.add_entry(g.base + kPageCount, &hook_page_count) &&
              in.hooks.add_entry(g.base + kPanelInit, &hook_panel_init) && in.hooks.add_entry(g.base + kScreenSetup, &hook_screen_setup);
    if (!g.ready) NXLOG_W(kTag, "a hook was refused: off");
}
}  // namespace

const Feature kCheatersChestFeature = {.name = "cheaters_chest", .install = &install, .remove = &restore, .game_frame = &frame};
}  // namespace nxrt::games::pkp
