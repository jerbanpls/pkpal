// SPDX-License-Identifier: GPL-3.0-or-later
// Game layer: a content's own saved state (layout::kContentSave*, kActContent*): 32 counters, 32 flags and 16 timers per content
// entry, in the save block of the entry's save slot (STGDAT for a stage's contents). A content's records step them (actions 0x1,
// 0xa, 0xb, 0xc, 0x14, 0x15) and wait on them (leaf 0xa for a flag; counters and timers through their own leaves), so a step that
// ran on one process only leaves every other process's records waiting on the old value. Seen with content 497 (Chef Dente's
// hamburger steak): rec 7 sets flag 0 when the player's own bag holds a frying pan, rec 8 sets flag 1 when it holds a hamburger
// steak; rec 12 (flag 0 set: "put the pan on the stove", scene 1217) and rec 13 (flag 1 set: scene 1227, which closes quest 388)
// wait on them, rec 11 (both clear) plays "ask the professor how to make a pan" (scene 1216).
// Writes go through the game's own action handlers (pure stores, layout.h); reads mirror the handlers' address computation.
#pragma once
#include <cstdint>
#include <string>

#include "core/pkp_contents_lists.h"
#include "core/pkp_guest.h"
#include "core/pkp_journal.h"
#include "core/pkp_layout.h"

namespace nxrt::games::pkp::contentsstate {

// The live entry of index (alive: status below kContentsEntryAlive), or 0.
inline uint64_t entry_at(uint64_t sc, uint32_t index) {
    if (!sc || index >= layout::kContentsEntryCount) return 0;
    const uint64_t entry = sc + layout::kContentsEntries + index * layout::kContentsEntrySize;
    if (!guest::ok(entry, layout::kContentsEntryStatus + 4) ||
        guest::rd<uint32_t>(entry + layout::kContentsEntryStatus) >= layout::kContentsEntryAlive)
        return 0;
    return entry;
}

// The entry's save block, found as the handlers find it (a plain read, no call, so it is safe from a message handler); 0 when the
// entry is not live or the save is not there.
inline uint64_t block_at(uint64_t base, uint64_t sc, uint32_t index) {
    const uint64_t entry = entry_at(sc, index);
    if (!entry || !guest::ok(entry, 4) || !guest::ok(base + layout::kSaveRoot, 8)) return 0;
    const uint64_t root = guest::rd<uint64_t>(base + layout::kSaveRoot);
    if (!root) return 0;
    const uint32_t slot = guest::rd<uint32_t>(entry);
    const uint64_t at = slot >= layout::kContentSaveSlotEnd ? root + layout::kContentSaveCommon
                        : slot < layout::kContentSaveStageSlot
                            ? root + layout::kContentSaveCommon + slot * layout::kContentSaveBlock
                            : root + layout::kContentSaveStage + (slot - layout::kContentSaveStageSlot) * layout::kContentSaveBlock;
    return guest::ok(at, layout::kContentSaveBlock) ? at : 0;
}

// The entry's flag; false: no live entry, no save, or a flag out of range.
inline bool flag(uint64_t base, uint64_t sc, uint32_t index, uint32_t f, bool* on) {
    const uint64_t b = f < layout::kContentFlagCount ? block_at(base, sc, index) : 0;
    if (!b) return false;
    *on = ((guest::rd<uint8_t>(b + layout::kContentFlags + (f >> 3)) >> (f & 7)) & 1) != 0;
    return true;
}

// All 32 flags of the entry (bit f = flag f; little-endian, so byte f >> 3 bit f & 7 is bit f of the word).
inline bool flags(uint64_t base, uint64_t sc, uint32_t index, uint32_t* out) {
    const uint64_t b = block_at(base, sc, index);
    if (!b) return false;
    *out = guest::rd<uint32_t>(b + layout::kContentFlags);
    return true;
}

inline bool counter(uint64_t base, uint64_t sc, uint32_t index, uint32_t n, int32_t* out) {
    const uint64_t b = n < layout::kContentCounterCount ? block_at(base, sc, index) : 0;
    if (!b) return false;
    *out = guest::rd<int32_t>(b + layout::kContentCounters + 4ull * n);
    return true;
}

// Timer n: its seconds and its running word.
inline bool timer(uint64_t base, uint64_t sc, uint32_t index, uint32_t n, float* seconds, uint32_t* running) {
    const uint64_t b = n < layout::kContentTimerCount ? block_at(base, sc, index) : 0;
    if (!b) return false;
    const uint64_t t = b + layout::kContentTimers + n * layout::kContentTimerSize;
    *seconds = guest::rd<float>(t);
    *running = guest::rd<uint32_t>(t + layout::kContentTimerRunning);
    return true;
}

// The game's handler of a content-state action id, or 0 when id is not one.
constexpr uint64_t handler_of(uint32_t id) {
    switch (id) {
    case layout::kActContentFlag: return layout::kContentFlagAction;
    case layout::kActContentTimerOn: return layout::kContentTimerOnAction;
    case layout::kActContentTimerOff: return layout::kContentTimerOffAction;
    case layout::kActContentTimerZero: return layout::kContentTimerZeroAction;
    case layout::kActContentAdd: return layout::kContentAddAction;
    case layout::kActContentSet: return layout::kContentSetAction;
    default: return 0;
    }
}

// What the action at `at` touches, read now: "flag 0 clear", "counter 3 = 7", "timer 2 (4.0 s, running 1)"; "(not read)".
inline std::string slot_text(uint64_t base, uint64_t sc, uint32_t index, uint64_t at) {
    const uint32_t id = guest::rd<uint32_t>(at), n = guest::rd<uint32_t>(at + 4);
    bool on = false;
    int32_t v = 0;
    float secs = 0;
    uint32_t running = 0;
    switch (id) {
    case layout::kActContentFlag:
        return flag(base, sc, index, n, &on) ? journal::fmt("flag %u %s", n, on ? "set" : "clear") : journal::fmt("flag %u (not read)", n);
    case layout::kActContentAdd: case layout::kActContentSet:
        return counter(base, sc, index, n, &v) ? journal::fmt("counter %u = %d", n, v) : journal::fmt("counter %u (not read)", n);
    default:
        return timer(base, sc, index, n, &secs, &running) ? journal::fmt("timer %u (%.1f s, running %u)", n, secs, running)
                                                          : journal::fmt("timer %u (not read)", n);
    }
}

// The step's words as a text: "set flag 0", "counter 3 += 2", "start timer 1".
inline std::string step_text(uint64_t at) {
    const uint32_t id = guest::rd<uint32_t>(at), n = guest::rd<uint32_t>(at + 4);
    switch (id) {
    case layout::kActContentFlag: {
        const uint32_t v = guest::rd<uint32_t>(at + 8);
        return v == layout::kContentFlagSet ? journal::fmt("set flag %u", n)
               : v == layout::kContentFlagClear ? journal::fmt("clear flag %u", n)
                                                : journal::fmt("flag %u value %u (not 1 or 2)", n, v);
    }
    case layout::kActContentAdd: return journal::fmt("counter %u += %d", n, guest::rd<int32_t>(at + 8));
    case layout::kActContentSet: return journal::fmt("counter %u = %d", n, guest::rd<int32_t>(at + 8));
    case layout::kActContentTimerOn: return journal::fmt("start timer %u", n);
    case layout::kActContentTimerOff: return journal::fmt("stop timer %u", n);
    case layout::kActContentTimerZero: return journal::fmt("zero timer %u", n);
    default: return journal::fmt("action 0x%x", id);
    }
}

// The content-state action at `at` run as the interpreter runs it: handler(words, entry index). The handler checks the entry, the
// slot and (for a flag) the value. False when at is not a content-state action or the entry has no save block here.
inline bool run(::Ctx* c, uint64_t base, uint64_t sc, uint64_t at, uint32_t index) {
    if (!c || !guest::ok(at, 12)) return false;
    const uint64_t h = handler_of(guest::rd<uint32_t>(at));
    if (!h || !block_at(base, sc, index)) return false;
    guest::call(c, base + h, at, index);
    return true;
}

// "flag 0 set" / "flag 0 clear" / "flag 0 value v (not 1 or 2)".
inline std::string flag_text(uint32_t f, uint32_t value) {
    const char* v = value == layout::kContentFlagSet ? "set" : value == layout::kContentFlagClear ? "clear" : nullptr;
    return v ? journal::fmt("flag %u %s", f, v) : journal::fmt("flag %u value %u (not 1 or 2)", f, value);
}

// The record's flag leaves ([0xa, 0, flag, value]) against this process's flags, for lines: "flag 0 clear (here set: does not
// hold), ..."; empty when its condition has none. *all_hold false when one of them does not hold here (unread ones do not count).
inline std::string flag_leaves_text(uint64_t base, uint64_t sc, uint64_t rec, bool* all_hold) {
    std::string t;
    if (all_hold) *all_hold = true;
    if (!sc || !guest::ok(rec + layout::kContentsRecCond, 8)) return t;
    const uint32_t index = guest::rd<uint32_t>(rec + layout::kContentsRecEntry);
    const uint64_t cond = guest::rd<uint64_t>(rec + layout::kContentsRecCond);
    contentslists::each_leaf(cond, layout::kCondContentFlag, 16, [&](uint64_t at, uint64_t left) {
        if (left < 16) return false;
        const uint32_t f = guest::rd<uint32_t>(at + 8), value = guest::rd<uint32_t>(at + 12);
        if (f >= layout::kContentFlagCount || (value != layout::kContentFlagSet && value != layout::kContentFlagClear))
            return false;   // an argument word equal to 0xa, not a leaf
        bool on = false;
        const bool read = flag(base, sc, index, f, &on);
        const bool holds = read && on == (value == layout::kContentFlagSet);
        if (read && !holds && all_hold) *all_hold = false;
        if (!t.empty()) t += ", ";
        t += flag_text(f, value) + (read ? (on ? " (here set: " : " (here clear: ") + std::string(holds ? "holds)" : "does not hold)")
                                         : std::string(" (not read here)"));
        return false;
    });
    return t;
}

}  // namespace nxrt::games::pkp::contentsstate
