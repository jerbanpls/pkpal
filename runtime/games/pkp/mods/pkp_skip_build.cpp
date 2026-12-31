// SPDX-License-Identifier: GPL-3.0-or-later
// Building Time Skip (a button of the Cheats tab): the build time of every building whose construction has started is skipped in place.
//
// What it relies on (main 3.0.0; core/pkp_layout.h "building kits and construction"):
//  * The stage data's 16 build records, **(main + kCharaStatusRoot) + kBuildRecords + slot * kBuildRecordSize: +0 the building's 6-byte
//    key, +6 bit 0 active, +0x10 f32 start (seconds of the day; -1 before the build starts), +0x1b flags, +0x20 a builder at work.
//  * kPlacedObjectByKey(&key) -> the building (the game's own lookup, called the same way at 0x4e2ac4). Before anything is written the
//    building must point back: its slot byte is this slot and its key bytes (+0x18 u32, +0x1c u16) are the record's.
//  * Started: only a building in state 7 or 8 (the two construction ticks, kBuildTick7 / kBuildTick8, the only states whose build timer runs)
//    with a start time is touched. A building still waiting for its materials, its residents or the player's Start is left alone.
//  * The building's vt+0x5c8 returns its build length in seconds (s0). It is not capped at a day: buildings that finish "next day"
//    (the Gray Hut among them) return exactly 86400, and nothing in the ticks limits it.
//  * How the ticks keep time (kBuildTick7 / kBuildTick8, static reading of 3.0.0): +0x38 is the seconds built so far. While it is
//    below the length, each tick works out the seconds since the record's start from the game clock (now - start, plus one day
//    (0x20f854 returns 86400.0) when the clock has passed midnight) and raises +0x38 to it; it never lowers it. Once +0x38 reaches the
//    length, that clock step is skipped and the building goes on to its scaffold steps and completion. So the clock alone can never
//    finish a build of a day or more; writing the length into +0x38 does, for any length.
//  * The record's start is still moved back, so the clock and +0x38 agree: by the length, or, for a day or more (which a
//    seconds-of-the-day start cannot hold), by one second under a day, the longest it can show. The ticks no longer read it once
//    +0x38 has reached the length. No state byte is written, no tick is called.
//  * The builder: the timer runs whether or not a builder is at work; only the scaffold steps wait for one, except the first step and
//    buildings whose record flags have bit 2 (0x9251a8 in the ticks). So the time is skipped either way; a building
//    that still needs its builder finishes as soon as one is at work, and the row says so.
//  * Only on game 3.0.0 (the length's vtable slot is the 3.0.0 one), and during Link Play only on the host (a visitor's buildings are the
//    host's). Every record is logged (state, start, step, flags, builder, length, seconds built, what was done), so a report says why.
#include "mods/pkp_skip_build.h"

#include <cmath>

#include "core/pkp_guest.h"
#include "core/pkp_layout.h"
#include "nxrt/log.h"

namespace nxrt::games::pkp::skip_build {
namespace {

constexpr const char* kTag = "pkp";
constexpr uint64_t kVtLength = 0x5c8;        // building vt (3.0.0): () -> s0 build length, seconds
constexpr uint8_t kStateDone = 0xc;          // building +kBuildState when finished
constexpr uint8_t kStateTick7 = 7, kStateTick8 = 8;   // the construction states whose build timer runs (kBuildTick7 / kBuildTick8)
constexpr uint64_t kRecordFlags = 0x1b;      // record +: u8 flags; bit 2: the scaffold steps go on without a builder
constexpr uint8_t kFlagNoBuilder = 0x04;
constexpr float kDay = 86400.0f;             // the game's day, seconds (0x20f854)
constexpr float kMaxLength = 365.0f * kDay;  // not a game limit: a length past a year is taken as a misread value

using guest::ok;
using guest::rd;

uint64_t g_base = 0;

enum class Skip { Done, DoneNeedsBuilder, NotStarted, NotFound, AlreadyDone, BadLength };

const char* skip_name(Skip k) {
    switch (k) {
        case Skip::Done: return "finished";
        case Skip::DoneNeedsBuilder: return "time skipped, finishes when its builder is at work";
        case Skip::NotStarted: return "not started (materials, residents or Start still missing), left alone";
        case Skip::NotFound: return "building not found, left alone";
        case Skip::AlreadyDone: return "already done or finishing";
        case Skip::BadLength: return "length not readable, left alone";
    }
    return "?";
}

// The last run's result, for the row's text (the Settings screen, game thread).
const char* g_result = "No Change";

// One record: skip its building's build time in place (A+B). rec is mapped (checked by the caller).
Skip finish_one(::Ctx* c, uint64_t root, uint32_t slot, uint64_t rec) {
    const uint8_t builder = rd<uint8_t>(rec + layout::kBuildRecordWorking), flags = rd<uint8_t>(rec + kRecordFlags);
    const float rec_start = rd<float>(rec + layout::kBuildRecordStart);
    const uint64_t obj = guest::call(c, g_base + layout::kPlacedObjectByKey, rec);
    // The building must point back at this record before anything is read from it or written.
    if (!ok(obj, layout::kBuildObjElapsed + 4) || !ok(obj + layout::kBuildObjKey, 6) || !ok(obj + layout::kBuildSlot, 1) ||
        !ok(obj + layout::kBuildState, 1) || !ok(obj + layout::kBuildStep, 1) || rd<uint8_t>(obj + layout::kBuildSlot) != slot ||
        rd<uint32_t>(obj + layout::kBuildObjKey) != rd<uint32_t>(rec) || rd<uint16_t>(obj + layout::kBuildObjKey + 4) != rd<uint16_t>(rec + 4)) {
        NXLOG_I(kTag, "building time skip: slot %u: builder %u, flags 0x%02x, start %d: %s", slot, builder, flags,
                static_cast<int>(rec_start), skip_name(Skip::NotFound));
        return Skip::NotFound;
    }
    const int state = rd<int8_t>(obj + layout::kBuildState);
    const unsigned step = rd<uint8_t>(obj + layout::kBuildStep);
    float length = 0.0f, built = rd<float>(obj + layout::kBuildObjElapsed);
    Skip result;
    if (state == kStateDone) {
        result = Skip::AlreadyDone;
    } else if ((state != kStateTick7 && state != kStateTick8) || !(rec_start >= 0.0f)) {
        result = Skip::NotStarted;
    } else {
        const uint64_t vt = rd<uint64_t>(obj);
        if (ok(vt + kVtLength, 8)) {
            ::Ctx after;
            guest::call_nf<1, 0>(c, rd<uint64_t>(vt + kVtLength), {obj}, {}, &after);
            length = after.v[0].f[0];
        }
        if (!(length > 0.0f && length < kMaxLength) || !(built >= 0.0f)) result = Skip::BadLength;
        else if (built >= length) result = Skip::AlreadyDone;   // the ticks finish it by themselves
        else result = builder || (flags & kFlagNoBuilder) ? Skip::Done : Skip::DoneNeedsBuilder;
    }
    if (result == Skip::Done || result == Skip::DoneNeedsBuilder) {
        const float now = rd<float>(root + layout::kDaytime);
        const float back = length < kDay ? length : kDay - 1.0f;   // a seconds-of-the-day start can show under a day only
        float start = std::fmod(now - back + kDay, kDay);
        if (!(start >= 0.0f)) start = 0.0f;
        guest::wr<float>(rec + layout::kBuildRecordStart, start);
        guest::wr<float>(obj + layout::kBuildObjElapsed, length);
        NXLOG_I(kTag, "building time skip: slot %u: state %d, step %u, flags 0x%02x, builder %u, length %d s, %d s built before, start "
                "now %d s of the day: %s", slot, state, step, flags, builder, static_cast<int>(length), static_cast<int>(built),
                static_cast<int>(start), skip_name(result));
    } else {
        NXLOG_I(kTag, "building time skip: slot %u: state %d, step %u, flags 0x%02x, builder %u, start %d, length %d s, %d s built: %s",
                slot, state, step, flags, builder, static_cast<int>(rec_start), static_cast<int>(length), static_cast<int>(built),
                skip_name(result));
    }
    return result;
}

void install(const FeatureInstall& in) { g_base = in.base; }

}  // namespace

bool finish_all(::Ctx* c) {
    g_result = "No Change";
    if (!g_base || !c) return false;
    if ((guest::call(c, g_base + layout::kIsOnline, 0) & 1) && !(guest::call(c, g_base + layout::kIsHost, 0) & 1)) {
        NXLOG_I(kTag, "building time skip: refused, Link Play and this player is not the host");
        g_result = "Host only";
        return false;
    }
    const uint64_t root = guest::deref(guest::deref(g_base + layout::kCharaStatusRoot));
    if (!root || !ok(root + layout::kDaytime, 4) ||
        !ok(root + layout::kBuildRecords, layout::kBuildRecordCount * layout::kBuildRecordSize)) {
        NXLOG_I(kTag, "building time skip: no stage loaded, nothing changed");
        return false;
    }
    int done = 0, needs_builder = 0, not_started = 0, not_found = 0, bad = 0, finishing = 0, active = 0;
    for (uint32_t slot = 0; slot < layout::kBuildRecordCount; ++slot) {
        const uint64_t rec = root + layout::kBuildRecords + slot * layout::kBuildRecordSize;
        if (!(rd<uint8_t>(rec + layout::kBuildRecordActive) & 1)) continue;
        ++active;
        switch (finish_one(c, root, slot, rec)) {
            case Skip::Done: ++done; break;
            case Skip::DoneNeedsBuilder: ++needs_builder; break;
            case Skip::NotStarted: ++not_started; break;
            case Skip::NotFound: ++not_found; break;
            case Skip::BadLength: ++bad; break;
            case Skip::AlreadyDone: ++finishing; break;
        }
    }
    NXLOG_I(kTag, "building time skip: %d finished, %d skipped and waiting for a builder, %d not started, %d already finishing, "
            "%d not found, %d not read", done, needs_builder, not_started, finishing, not_found, bad);
    if (done || needs_builder) g_result = needs_builder ? (done ? "Done; some need a builder" : "Done; needs a builder") : "Done";
    else if (not_started) g_result = "Not started yet";
    else if (finishing) g_result = "Already finishing";
    else if (!active) g_result = "Nothing being built";
    return done + needs_builder > 0;
}

const char* result_text() { return g_result; }

extern const Feature kSkipBuildFeature;
const Feature kSkipBuildFeature = {.name = "skip_build", .install = &install};

}  // namespace nxrt::games::pkp::skip_build
