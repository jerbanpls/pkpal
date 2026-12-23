// SPDX-License-Identifier: GPL-3.0-or-later
// In-game Options: the option ids our slots use, and their records (pkp_options_internal.h, ids).
//
// The game's Settings rows are the records of one data table (manager + 0x10 + kOptionTable), looked up by id through the table's sheet
// (vtable +0x38 (0) gives the sheet, sheet vtable +0x30 (id) an entry whose +8 is the record). The screen walks ids 0..0x32.
// The game has rows up to id 0x2c (0xf771d8; handlers for 0x25..0x28 and 0x2a..0x2c, the "Screen" tab among them), so the slots are ids
// 0x34..0x41, past the walk's end (0x33). Their records are ours: the sheet gets a copy of its vtable whose lookup serves them and
// passes every other id to the game's. Four hooks let the screen reach them: its two walks over the ids (the value vector and the row
// list) go on from the game's last id to our first, and its two "id 1..0x32" tests (the row redraw and the row's widget) pass ours.
// The game's ids, records and get/set stay the game's.
#include "ui/pkp_options_internal.h"
#include "core/pkp_guest.h"
#include "core/pkp_hook_set.h"
#include "core/pkp_layout.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <iterator>

#include "nxrt/dispatch.h"
#include "nxrt/log.h"
#include "nxrt/memory.h"

namespace nxrt::games::pkp::options_detail::ids {
namespace {

using guest::call;
using guest::rd;
using guest::wr;

constexpr uint64_t kOptionTable = 0x10 + 0x910;
constexpr uint32_t kWalkEnd = 0x33;            // the screen's walks over the ids stop here (0x1120244, 0x1120628)
static_assert(kFirst > kWalkEnd, "the walk ends at 0x33, so no slot may be that id");
static_assert(kFirst + kSlots <= 0x100, "an id is a byte");

// The walks: an inline hook at the walk's step (add 1 to the id).
constexpr uint64_t kVectorStep = M(0x1120240);   // the value vector's fill (0x11201c0): add w22, w22, #1
constexpr uint64_t kListStep = M(0x1120620);     // the row list (0x11205a0): add x21, x21, #1, then x26 (id << 32 | 0x27) += 1 << 32
// The tests: an inline hook where w8 = (id - 1) & 0xff is about to be tested below 0x32.
constexpr uint64_t kRedrawTest = M(0x1120b38);   // the row redraw (0x11208c0), w26 = the id: mov w9, #0x32 before ccmp w8, w9
constexpr uint64_t kWidgetTest = M(0x1125a08);   // the row's widget for an id (0x1125880): cmp w8, #0x32

constexpr int kVtBefore = 2, kVtSlots = 64;     // the sheet's vtable as copied: two words before it (type info), 64 slots
constexpr int kLookupSlot = 0x30 / 8;

// Ours, in guest memory: the sheet's vtable copy, an entry and a record per slot.
struct Own {
    uint64_t vt[kVtBefore + kVtSlots];
    uint64_t entry[kSlots][2];                  // {id, record}, as the game's entries are read (+8)
    uint8_t rec[kSlots][24];
};

struct State {
    Own* own = nullptr;
    uint64_t sheet = 0, game_vt = 0, game_lookup = 0, thunk = 0;
    uint8_t* rec[kSlots] = {};
    bool probed = false;
    std::array<int, 256> rows{};                // the game's rows per group, as the table held them at the last open
} s;

uint64_t sheet_of(::Ctx* c, uint64_t base) {
    const uint64_t mgr = rd<uint64_t>(base + layout::kTables);
    const uint64_t t = mgr ? rd<uint64_t>(mgr + kOptionTable) : 0;
    return t ? call(c, rd<uint64_t>(rd<uint64_t>(t) + 0x38), t) : 0;
}

// A record as the game's lookup finds it (0 if none or not a row: order +0x15 is 0).
uint64_t game_record(::Ctx* c, uint64_t sheet, uint64_t lookup, uint32_t id) {
    const uint64_t entry = call(c, lookup, sheet, id);
    const uint64_t rec = entry && guest::ok(entry, 16) ? rd<uint64_t>(entry + 8) : 0;
    return rec && guest::ok(rec, 24) ? rec : 0;
}

bool is_slot(uint32_t id) { return id - kFirst < static_cast<uint32_t>(kSlots); }

// The sheet's lookup with our vtable: our entries for the slot ids, the game's lookup for every other id.
void lookup(::Ctx* c) {
    const uint32_t id = static_cast<uint32_t>(c->x[1]);
    if (c->x[0] == s.sheet && is_slot(id)) {
        c->x[0] = reinterpret_cast<uint64_t>(&s.own->entry[id - kFirst][0]);
        return;
    }
    c->x[0] = guest::call_n<2>(c, s.game_lookup, {c->x[0], c->x[1]});
}

// Once per table: what the game's lookup answers past the walk (6.8: the fix does not rely on it), and where it is.
void probe(::Ctx* c, uint64_t base, uint64_t sheet, uint64_t lookup_fn) {
    NXLOG_I(kTag, "options: option table sheet %llx, vtable main+0x%llx, lookup main+0x%llx", static_cast<unsigned long long>(sheet),
            static_cast<unsigned long long>(rd<uint64_t>(sheet) - base), static_cast<unsigned long long>(lookup_fn - base));
    for (uint32_t id = kWalkEnd; id < kFirst + kSlots; ++id) {
        const uint64_t entry = call(c, lookup_fn, sheet, id);
        const uint64_t rec = entry && guest::ok(entry, 16) ? rd<uint64_t>(entry + 8) : 0;
        NXLOG_I(kTag, "options: the table's lookup, id 0x%x: entry %llx, record %llx%s", id, static_cast<unsigned long long>(entry),
                static_cast<unsigned long long>(rec), rec && guest::ok(rec, 24) && rd<uint8_t>(rec + 0x15) ? " (a row)" : "");
    }
    // Ours start as zeros and write_records fills them: the bytes of a game row and of an empty id, to compare.
    for (const uint32_t id : {0x25u, 0x2du}) {
        const uint64_t entry = call(c, lookup_fn, sheet, id);
        const uint64_t rec = entry && guest::ok(entry, 16) ? rd<uint64_t>(entry + 8) : 0;
        if (!rec || !guest::ok(rec, 24)) continue;
        char hex[24 * 3 + 1] = {};
        for (int i = 0; i < 24; ++i) std::snprintf(hex + 3 * i, 4, "%02x ", rd<uint8_t>(rec + i));
        NXLOG_I(kTag, "options: id 0x%x entry %016llx %016llx, record %s", id, static_cast<unsigned long long>(rd<uint64_t>(entry)),
                static_cast<unsigned long long>(rd<uint64_t>(entry + 8)), hex);
    }
}

// The sheet's vtable is our copy (again after the game made a new sheet or put its own back).
bool serve(::Ctx* c, uint64_t base, uint64_t sheet) {
    if (sheet == s.sheet && rd<uint64_t>(sheet) == reinterpret_cast<uint64_t>(&s.own->vt[kVtBefore])) return true;
    const uint64_t vt = rd<uint64_t>(sheet);
    if (!guest::ok(vt - kVtBefore * 8, (kVtBefore + kVtSlots) * 8)) return false;
    if (!s.own) {
        const uint64_t at = mem::alloc_kernel(sizeof(Own));
        if (!at) return false;
        s.own = reinterpret_cast<Own*>(at);
        std::memset(s.own, 0, sizeof(Own));
        s.thunk = hle_register("pkp_options_slot_lookup", &lookup);
        for (int i = 0; i < kSlots; ++i) {
            s.own->entry[i][0] = kFirst + i;
            s.own->entry[i][1] = reinterpret_cast<uint64_t>(s.own->rec[i]);
            s.rec[i] = s.own->rec[i];
        }
    }
    if (sheet != s.sheet) {
        s.game_vt = vt;
        s.game_lookup = rd<uint64_t>(vt + kLookupSlot * 8);
        probe(c, base, sheet, s.game_lookup);
        std::memcpy(s.own->vt, reinterpret_cast<const void*>(vt - kVtBefore * 8), sizeof s.own->vt);
        s.own->vt[kVtBefore + kLookupSlot] = s.thunk;
        s.sheet = sheet;
    }
    wr<uint64_t>(sheet, reinterpret_cast<uint64_t>(&s.own->vt[kVtBefore]));
    NXLOG_I(kTag, "options: our records serve ids 0x%x..0x%x of the option table", kFirst, kFirst + kSlots - 1);
    return true;
}

// The game's rows per group, and on the first open each game row on an id a later game version may have added (6.8).
void count_rows(::Ctx* c, uint64_t sheet) {
    const uint64_t lookup_fn = rd<uint64_t>(rd<uint64_t>(sheet) + 0x30);
    s.rows.fill(0);
    for (uint32_t id = 0; id < kWalkEnd; ++id) {
        const uint64_t rec = game_record(c, sheet, lookup_fn, id);
        if (!rec || rd<uint8_t>(rec + 0x15) == 0) continue;
        ++s.rows[rd<uint8_t>(rec + 0x12)];
        if (!s.probed && id >= 0x25)
            NXLOG_I(kTag, "options: id 0x%x is a row of the game's: group %u, category %u, text %u", id, rd<uint8_t>(rec + 0x12),
                    rd<uint8_t>(rec + 0x13), rd<uint16_t>(rec));
    }
    if (!s.probed)
        for (int grp = 0; grp < 256; ++grp)
            if (s.rows[grp]) NXLOG_I(kTag, "options: the game's group %d has %d rows", grp, s.rows[grp]);
    s.probed = true;
}

// The step of a walk: from the game's last id on to our first, and from our last to the walk's end.
uint32_t step_from(uint32_t id) {
    if (id == kWalkEnd - 1) return kFirst - 1;
    if (id == kFirst + kSlots - 1) return kWalkEnd - 1;
    return id;
}

void hook_vector_step(::Ctx* c, uint64_t, void*) { c->x[22] = step_from(static_cast<uint32_t>(c->x[22])); }

void hook_list_step(::Ctx* c, uint64_t, void*) {
    const uint64_t id = step_from(static_cast<uint32_t>(c->x[21]));
    c->x[21] = id;
    c->x[26] = id << 32 | (c->x[26] & 0xffffffffull);
}

void hook_redraw_test(::Ctx* c, uint64_t, void*) {
    if (is_slot(static_cast<uint32_t>(c->x[26]))) c->x[8] = 0;
}

void hook_widget_test(::Ctx* c, uint64_t, void*) {
    if (is_slot((static_cast<uint32_t>(c->x[8]) & 0xff) + 1)) c->x[8] = 0;
}

}  // namespace

uint8_t** records(::Ctx* c, uint64_t base) {
    const uint64_t sheet = sheet_of(c, base);
    if (!sheet) return nullptr;
    count_rows(c, sheet);   // before serve: the game's own lookup
    const bool ok = serve(c, base, sheet);
    NXLOG_I(kTag, "options: our slots are ids 0x%x..0x%x (past the game's ids, our records)", kFirst, kFirst + kSlots - 1);
    return ok ? s.rec : nullptr;
}

int game_rows(uint8_t group) { return s.rows[group]; }

void install(HookSet& hooks, uint64_t base) {
    hooks.add_inline(base + kVectorStep, &hook_vector_step);
    hooks.add_inline(base + kListStep, &hook_list_step);
    hooks.add_inline(base + kRedrawTest, &hook_redraw_test);
    hooks.add_inline(base + kWidgetTest, &hook_widget_test);
}

void restore() {
    if (s.sheet && s.own && guest::ok(s.sheet, 8) && rd<uint64_t>(s.sheet) == reinterpret_cast<uint64_t>(&s.own->vt[kVtBefore]))
        wr<uint64_t>(s.sheet, s.game_vt);
    s.sheet = 0;   // the next install serves the sheet again; own memory and the thunk are kept
}

}  // namespace nxrt::games::pkp::options_detail::ids
