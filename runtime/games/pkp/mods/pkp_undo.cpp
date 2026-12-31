// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKP2NX contributors
// Undo Last Block: takes back the last block the player placed or broke, up to ten, newest first. Static reading of main
// 3.0.0; plain blocks ran on a Lite (2026-12-30).
//
// An undo is what the player could do by hand, through the game's own functions: a placed block is broken and its item goes to the bag,
// a broken block is placed again with its item from the bag. The item moves first and moves back if the block did not, so an item is
// never copied or lost. Only plain blocks: no furniture, plants, or paths made of parts (block ids from kFirstPart).
//
// How the steps are noted:
//  * 0x5fa400 places what the player holds: 0x5fb190 at kPlaceCall (x1 item slot, x2 cell, x6 who), back at kPlaced with w0 0 = placed.
//    The item is taken after that, by 0x316eac at kTakeCall (x0 player, x1 item; returns how many were not taken). Only a block whose
//    item was taken is a step.
//  * 0xa99c70 breaks a block (w1 x, w2 y, w3 z, w4 "a player did it") and gives nothing itself. The block's own item is given right after
//    it: kHitItem for one cell (x1 the slot), kAreaItem for an area (the slot at sp). A block that gives something else reaches neither,
//    and cannot be put back.
#include "mods/pkp_undo.h"

#include "core/pkp_items.h"
#include "core/pkp_settings.h"
#include "nxrt/log.h"

namespace nxrt::games::pkp::undo {
namespace {
const char* g_result = "Nothing to undo";
}
const char* result_text() { return g_result; }

namespace {

using guest::rd;

constexpr uint64_t kPlaceCall = M(0x5fadc4), kPlaced = M(0x5fadc8), kTakeCall = M(0x316744);
constexpr uint64_t kHitItem = M(0x477958), kAreaItem = M(0x47afcc);
constexpr uint64_t kBagAdd = M(0x313290);      // (player, item, result, 1, 1) -> 1: all of it is in the bag
constexpr uint64_t kBagTake = M(0x31741c);     // (player, item) -> u16 how many were not taken
constexpr uint64_t kPartAt = M(0x161a18);      // (world, x, y, z) -> the part that stands in this cell
constexpr uint64_t kPlacedByPlayer = M(0x1938c0);   // (x, y, z) -> bit 0
constexpr uint64_t kPlacerOf = M(0x2e352c), kStatePlacers = 0xc8, kPlacers = 0x1870;   // as 0x83ca54 gets 0x5fb190's x0
constexpr uint64_t kBlockSize = M(0x3852502);  // s16[3]
constexpr uint64_t kPlaceFlags = 0x35;         // item record: bit 1 is 0x5fb190's w7
constexpr uint32_t kBlockMask = 0x7ff, kFirstPart = 0x486, kWordMask = 0x7fffffff;
constexpr int kMostSteps = 10;

struct Cell { int16_t x, y, z; };
struct Step {
    Cell at;
    uint16_t block;    // the cell's word: the block id and its color
    bool placed;       // else broken
    uint32_t item;     // the block's item; 0: it gave none
};

uint64_t g_base;
Step g_steps[kMostSteps];
int g_count;
Step g_placing;        // the placement between its four hooks
enum class Placing : uint8_t { None, Asked, Done, Taking } g_state;
uint64_t g_player;
uint8_t g_stage;

uint64_t local_player() { return guest::deref(guest::deref(g_base + layout::kPlayerManager) + layout::kManagerPlayer); }
bool online(::Ctx* c) { return guest::call(c, g_base + layout::kIsOnline, 0) & 1; }
bool noting(::Ctx* c) { return !online(c); }
// A block that is gone leaves its color in the cell, so only the block id tells whether something is there.
bool empty(uint16_t word) { return !(word & kBlockMask); }
bool plain(uint16_t word) { return !empty(word) && (word & kBlockMask) < kFirstPart; }

// The cell's word (as 0x5fb190 reads it); false outside the world.
bool read_cell(Cell a, uint16_t& word) {
    if ((a.x | a.z) & ~0x7ff || a.y & ~0x7f) return false;
    const uint64_t world = guest::deref(g_base + layout::kWorld);
    const uint64_t map = guest::deref(world + layout::kWorldChunkMap), cells = guest::deref(world + layout::kWorldCells);
    uint16_t chunk;
    if (!map || !cells || !guest::read(map + 2 * ((a.x >> 5) + (a.z >> 5) * 64), chunk) || chunk >= layout::kChunkSlots) return false;
    return guest::read(cells + chunk * layout::kChunkBytes + 3 * (a.y << 10 | (a.z & 31) << 5 | (a.x & 31)), word);
}

void push(const Step& s) {
    if (g_count == kMostSteps) std::memmove(g_steps, g_steps + 1, --g_count * sizeof(Step));
    g_steps[g_count++] = s;
}

int hook_place(::Ctx* c, uint64_t, void*) {
    g_state = Placing::None;
    if (!noting(c) || c->x[6] != local_player()) return 0;
    g_placing = {rd<Cell>(c->x[2]), 0, true, rd<uint32_t>(c->x[1] + items::kSlotPayload) & kWordMask};
    uint16_t before;
    if (read_cell(g_placing.at, before) && empty(before)) g_state = Placing::Asked;
    return 0;
}

int hook_placed(::Ctx* c, uint64_t, void*) {
    if (g_state != Placing::Asked) return 0;
    const bool there = !static_cast<uint32_t>(c->x[0]) && read_cell(g_placing.at, g_placing.block) && plain(g_placing.block);
    g_state = there ? Placing::Done : Placing::None;
    return 0;
}

int hook_take(::Ctx* c, uint64_t, void*) {
    if (g_state != Placing::Done || c->x[0] != local_player() ||
        (rd<uint32_t>(c->x[1] + items::kSlotPayload) & kWordMask) != g_placing.item) return 0;
    g_state = Placing::Taking;
    return 0;
}

int hook_taken(::Ctx* c, uint64_t, void*) {
    if (g_state != Placing::Taking) return 0;
    if (!static_cast<uint16_t>(c->x[0])) push(g_placing);
    g_state = Placing::None;
    return 0;
}

int hook_break(::Ctx* c, uint64_t, void*) {
    if (!static_cast<uint32_t>(c->x[4]) || !noting(c)) return 0;
    Step s{{static_cast<int16_t>(c->x[1]), static_cast<int16_t>(c->x[2]), static_cast<int16_t>(c->x[3])}, 0, false, 0};
    if (read_cell(s.at, s.block) && plain(s.block)) push(s);
    return 0;
}

// The item of the block just broken.
void broke_into(uint64_t slot) {
    if (g_count && !g_steps[g_count - 1].placed && !g_steps[g_count - 1].item)
        g_steps[g_count - 1].item = rd<uint32_t>(slot + items::kSlotPayload) & kWordMask;
}
int hook_hit_item(::Ctx* c, uint64_t, void*) { broke_into(c->x[1]); return 0; }
int hook_area_item(::Ctx* c, uint64_t, void*) { broke_into(c->x[31]); return 0; }

// The memory of the calls below: the game functions' stack arguments first, then what they get by pointer.
struct Frame {
    uint64_t stack[8];
    struct { uint64_t vtable; uint32_t word; uint16_t count; } item;   // an item slot, and the bag functions' item
    struct { uint32_t two; uint32_t rest[3]; } fit;                    // the bag's answer (0x1bda74)
    Cell cell, box[2];
    alignas(8) uint8_t placed[0x20];                                   // 0x5fb190's x5
};
Frame* frame(uint64_t sp, const Step& s) {
    Frame* const f = reinterpret_cast<Frame*>(sp);
    *f = {};
    f->item = {g_base + layout::kItemSlotVtable, s.item, 1};
    f->fit.two = 2;
    return f;
}
uint64_t at(const void* p) { return reinterpret_cast<uint64_t>(p); }

bool give(::Ctx* c, uint64_t player, const Step& s) {
    const uint64_t sp = guest::scratch(c, sizeof(Frame));
    Frame* const f = frame(sp, s);
    return guest::call(c, g_base + kBagAdd, player, at(&f->item), at(&f->fit), 1, 1, sp) & 1;
}
bool take(::Ctx* c, uint64_t player, const Step& s) {
    const uint64_t sp = guest::scratch(c, sizeof(Frame));
    return !static_cast<uint16_t>(guest::call(c, g_base + kBagTake, player, at(&frame(sp, s)->item), 0, 0, 0, sp));
}

// The arguments of 0x473048, a break that is not the player's: no tool, no drop.
void break_block(::Ctx* c, const Step& s) {
    const uint64_t sp = guest::scratch(c, sizeof(Frame));
    Frame* const f = frame(sp, s);
    f->stack[0] = 0x4012, f->stack[2] = 1;
    guest::call_n<8>(c, g_base + layout::kBreakLeaf, {s.block & kBlockMask, static_cast<uint64_t>(s.at.x), static_cast<uint64_t>(s.at.y),
                                                     static_cast<uint64_t>(s.at.z), 0, 2, 0, 0}, sp);
}

// As 0x83cc2c places an item without a tool. The game's own checks run: somebody in the way, a place it does not allow.
void place_block(::Ctx* c, uint64_t player, uint64_t record, const Step& s) {
    const uint64_t placers = guest::deref(guest::deref(g_base + layout::kGameState) + kStatePlacers);
    const uint64_t placer = placers ? guest::call(c, g_base + kPlacerOf, placers + kPlacers, 1) : 0;
    if (!placer) return;
    const uint64_t sp = guest::scratch(c, sizeof(Frame));
    Frame* const f = frame(sp, s);
    const Cell size = rd<Cell>(g_base + kBlockSize);
    f->cell = f->box[0] = s.at;
    f->box[1] = {static_cast<int16_t>(s.at.x + size.x), static_cast<int16_t>(s.at.y + size.y), static_cast<int16_t>(s.at.z + size.z)};
    guest::call_n<8>(c, g_base + layout::kPlaceBlock, {placer, at(&f->item), at(&f->cell), 0, at(f->box), at(f->placed), player,
                                                      rd<uint16_t>(record + kPlaceFlags) >> 1 & 1u}, sp);
}

bool part_at(::Ctx* c, Cell a) { return guest::call(c, g_base + kPartAt, rd<uint64_t>(g_base + layout::kWorld), a.x, a.y, a.z) != 0; }

// nullptr when the step is undone, else why not.
const char* take_back_placed(::Ctx* c, uint64_t player, const Step& s) {
    uint16_t now, above = 0;
    if (!read_cell(s.at, now) || now != s.block ||
        !(guest::call(c, g_base + kPlacedByPlayer, s.at.x, s.at.y, s.at.z) & 1)) return "Block has changed";
    const Cell up{s.at.x, static_cast<int16_t>(s.at.y + 1), s.at.z};
    if (read_cell(up, above) && ((above & kBlockMask) >= kFirstPart || part_at(c, up))) return "Something is on it";
    if (!give(c, player, s)) return "Bag is full";
    break_block(c, s);
    if (read_cell(s.at, now) && empty(now)) return nullptr;
    if (!take(c, player, s)) NXLOG_W("undo", "item %u stayed in the bag", s.item & items::kIdMask);
    return "Block did not break";
}

const char* put_back_broken(::Ctx* c, uint64_t player, const Step& s) {
    const uint64_t record = s.item ? items::record(c, g_base, s.item & items::kIdMask) : 0;
    if (!record || rd<uint8_t>(record + layout::kItemUseKind) != layout::kItemKindBlock ||
        rd<uint32_t>(record + layout::kItemBlockId) != (s.block & kBlockMask)) return "Can't put it back";
    uint16_t now;
    if (!read_cell(s.at, now) || !empty(now) || part_at(c, s.at)) return "Something is there";
    if (!take(c, player, s)) return "Item not in bag";
    place_block(c, player, record, s);
    if (read_cell(s.at, now) && !empty(now)) return nullptr;
    if (!give(c, player, s)) NXLOG_W("undo", "item %u did not go back into the bag", s.item & items::kIdMask);
    return "No room there";
}

void on_frame(::Ctx*) {
    const uint64_t player = local_player(), state = guest::deref(g_base + layout::kGameState);
    const uint8_t stage = state ? rd<uint8_t>(state + layout::kStateStage) : 0;
    if (player == g_player && stage == g_stage) return;
    g_player = player, g_stage = stage;
    g_count = 0;
    g_state = Placing::None;
}

void install(const FeatureInstall& in) {
    g_base = in.base;
    const bool all = in.hooks.add_mid(g_base + kPlaceCall, &hook_place) && in.hooks.add_mid(g_base + kPlaced, &hook_placed) &&
                     in.hooks.add_mid(g_base + kTakeCall, &hook_take) && in.hooks.add_mid(g_base + kTakeCall + 4, &hook_taken) && in.hooks.add_entry(g_base + layout::kBreakLeaf, &hook_break) &&
                     in.hooks.add_mid(g_base + kHitItem, &hook_hit_item) && in.hooks.add_mid(g_base + kAreaItem, &hook_area_item);
    if (!all) NXLOG_W("undo", "a hook was refused: some blocks are not noted");
}

}  // namespace

bool last_block(::Ctx* c) {
    const uint64_t player = local_player();
    if (!player || !g_count) { g_result = "Nothing to undo"; return false; }
    if (online(c)) { g_result = "Not in Link Play"; return false; }
    const Step s = g_steps[g_count - 1];
    const char* const why = s.placed ? take_back_placed(c, player, s) : put_back_broken(c, player, s);
    g_result = why ? why : "Undone";
    // A refused step goes, so that the one before it can be undone; what only needs the bag stays for another try.
    if (!why || (std::strcmp(why, "Bag is full") && std::strcmp(why, "Item not in bag"))) --g_count;
    NXLOG_I("undo", "%s block %u at %d %d %d, item %u: %s, %d left", s.placed ? "placed" : "broken", s.block & kBlockMask, s.at.x, s.at.y, s.at.z,
            s.item & items::kIdMask, g_result, g_count);
    return !why;
}

const Feature kUndoFeature = {.name = "undo", .install = &install, .game_frame = &on_frame};

}  // namespace nxrt::games::pkp::undo
