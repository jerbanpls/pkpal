// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKP2NX contributors
// Look-At Info (Key::LookAt): the name of the block, furniture or resident in the middle of the picture, shown in the game's own Nearby
// Habitats box (layout::kHomeBoxFilled): a heading, a name and up to five faces, part of the world's on-screen info.
//
// The box's frame function (0x107aa94) asks each frame whether the info may show (layout::kHudAllows), looks for a home near the player,
// fills the box and shows or hides it. Our one hook sits after the search, so it never runs while the info is hidden. With a target it
// takes the home away and leaves a room number that no room has: the game's fill then finds nothing to write, and the box shows. The
// texts are the game's own by number, in the player's language, and are set only when the target changes. Without a target the game's
// box is as it was; only its heading, which the game writes once, is put back.
// The search for the target runs on the game's frame, a few times a second.
#include <atomic>
#include <cstring>

#include "core/pkp_cells.h"
#include "core/pkp_feature.h"
#include "core/pkp_guest.h"
#include "core/pkp_items.h"
#include "core/pkp_layout.h"
#include "core/pkp_parts.h"
#include "core/pkp_settings.h"
#include "input/pkp_aim.h"
#include "nxrt/log.h"

namespace nxrt::games::pkp {
namespace {
using guest::rd;
using guest::wr;

constexpr uint32_t kEveryFrames = 4;
constexpr int kReach = 8;                   // cells from the player
constexpr float kBodyRadius = 70.f, kBodyMiddle = 50.f;   // a resident: a ball on the ground (a cell is 100)
constexpr uint32_t kFillFrames = 120;       // the box is filled this long after it comes up: right after a trip it loses the name once more
constexpr uint32_t kNoRoom = ~0u;           // 0x7aa4c0 compares it with u8 numbers

// A target: what it is << 16 | its number. The number is an item's, or for a resident its name's.
enum Kind : uint32_t { kNothing, kItem, kResident };

uint64_t g_base;
std::atomic<uint32_t> g_target;             // written by the game's frame, read where the box is updated
uint32_t g_tick, g_seen, g_logs;            // the game's frame: the thing seen last
uint32_t g_shown;                           // the box: the target it shows
uint32_t g_filled;                          // the box: how many frames it was up with this target and filled
uint64_t g_box;                             // the box that has our heading

// The thing in the middle of the picture: 1 << 16 | part, 2 << 16 | block, 3 << 16 | a resident's name; 0 for nothing near.
uint32_t look(::Ctx* c) {
    const uint64_t pm = guest::deref(g_base + layout::kPlayerManager), save = guest::deref(g_base + layout::kSaveRoot);
    const uint64_t player = pm ? guest::deref(pm + layout::kManagerPlayer) : 0;
    float from[3], dir[3];
    if (!player || !save || !aim::camera_look(player, from, dir)) return 0;
    const float length = __builtin_sqrtf(dir[0] * dir[0] + dir[1] * dir[1] + dir[2] * dir[2]);
    if (!(length > 1.f)) return 0;
    for (float& d : dir) d /= length;
    const auto along = [&](const float p[3]) { return (p[0] - from[0]) * dir[0] + (p[1] - from[1]) * dir[1] + (p[2] - from[2]) * dir[2]; };

    uint32_t seen = 0;
    float nearest = kReach * 100.f;
    int steps = 0;
    cells::walk(from, dir, [&](int x, int y, int z) {
        const float middle[3] = {static_cast<float>(x) * 100.f - 102350.f, static_cast<float>(y) * 100.f + 50.f, static_cast<float>(z) * 100.f - 102350.f};
        const float at = along(middle);
        if (at > nearest || ++steps > 3 * kReach) return true;
        if (const uint64_t part = parts::record_at(c, g_base, x, y, z)) seen = 1u << 16 | (rd<uint32_t>(part + 4) & 0xfff);
        else if (const uint16_t block = cells::block_at(g_base, x, y, z)) seen = 2u << 16 | block;
        if (seen) nearest = at + 50.f;      // a resident can stand in the cell's front half
        return seen != 0;
    });
    for (uint32_t slot = 0; slot < layout::kManagerKind2Count; ++slot) {
        const uint64_t actor = rd<uint64_t>(pm + layout::kManagerKind2 + slot * 8);
        if (!actor || rd<uint8_t>(actor + layout::kActorRemovedStateOff) == 8) continue;   // 8: it is leaving
        const uint32_t chara = rd<uint32_t>(actor + layout::kResidentChara);
        if (chara >= layout::kCharaCount) continue;
        const uint64_t status = save + layout::kCharaStatus + chara * layout::kCharaStatusStride;   // as its vtable +0x10 does (0x6e2d54)
        float p[3];
        std::memcpy(p, reinterpret_cast<const void*>(status + 0x10), sizeof p);
        p[1] += kBodyMiddle;
        const float at = along(p);
        if (!(at > 0.f && at < nearest)) continue;
        float off = 0.f;
        for (int i = 0; i < 3; ++i) {
            const float d = p[i] - from[i] - at * dir[i];
            off += d * d;
        }
        const uint16_t name = rd<uint16_t>(status + layout::kCharaStatusName);
        if (off > kBodyRadius * kBodyRadius || static_cast<uint16_t>(name - 1) >= 0x3ff) continue;   // the box's own limit (0x107ac58)
        nearest = at;
        seen = 3u << 16 | name;
    }
    return seen;
}

uint32_t target_of(::Ctx* c, uint32_t seen) {
    const uint32_t id = seen & 0xffff;
    if (seen >> 16 == 3) return kResident << 16 | id;
    uint32_t item = 0;
    if (seen >> 16 == 1) {
        item = guest::call(c, g_base + layout::kPartItem, id) & 0xffff;
    } else if (seen) {
        const uint64_t row = guest::call(c, g_base + layout::kBlockPart, id), part = row ? guest::deref(row + 8) : 0;
        item = part ? rd<uint16_t>(part + layout::kPartRowItem) : 0;
    }
    char name[2] = {};   // is there one: the PC beside the Pokemon Center has an item without a name
    if (item) items::plain_name(c, g_base, item, name, sizeof name);
    if (!name[0]) item = 0;
    return item ? kItem << 16 | item : 0;
}

void frame(::Ctx* c) {
    if (++g_tick % kEveryFrames) return;
    const uint64_t state = guest::deref(g_base + layout::kGameState);
    const bool on = settings::live_bool(settings::Key::LookAt) && state &&
                    rd<uint32_t>(state + layout::kTripRecord) >= layout::kStageRecordReady &&   // no town is loading
                    !(guest::call(c, g_base + layout::kIsOnline, 0) & 1);
    const uint32_t seen = on ? look(c) : 0;
    if (seen == g_seen) return;
    g_seen = seen;
    const uint32_t target = target_of(c, seen);
    g_target.store(target, std::memory_order_relaxed);
    if (target && g_logs < 16) {
        ++g_logs;
        NXLOG_I("pkp", "look-at: %s %u: %s %u", seen >> 16 == 1 ? "part" : seen >> 16 == 2 ? "block" : "resident", seen & 0xffff,
                target >> 16 == kItem ? "item" : "name", target & 0xffff);
    }
}

// After the search for a home: x19 the box, w21 the player's number; the home and the room found at x19 + kHomeBoxHome.
void hook_box(::Ctx* c, uint64_t, void*) {
    if (c->x[21] & 0xff) return;
    const uint64_t box = c->x[19];
    const uint32_t target = g_target.load(std::memory_order_relaxed);
    if (!target) {
        if (g_box == box) guest::call(c, g_base + layout::kTextPlain, box, layout::kHomeBoxHeading, layout::kTextNearbyHabitats);
        g_box = g_shown = 0;
        return;
    }
    wr<uint32_t>(box + layout::kHomeBoxHome, 0);
    wr<uint32_t>(box + layout::kHomeBoxHome + 4, kNoRoom);
    // Hidden, the box loses its text, and the game shows it right after this: then it is filled now and for a while after.
    const bool up = rd<uint32_t>(box + layout::kWidgetShown) - 1 < 2;
    if (!up || g_box != box || g_shown != target) g_filled = 0;
    else if (g_filled >= kFillFrames) return;
    g_box = box;
    g_shown = target;
    g_filled += up;
    const uint32_t number = target & 0xffff;
    const bool face = target >> 16 == kResident && rd<uint64_t>(box + layout::kHomeBoxFaces + 0x10);   // + 0x10: room for this many
    if (face) wr<uint32_t>(rd<uint64_t>(box + layout::kHomeBoxFaces), number);
    wr<uint64_t>(box + layout::kHomeBoxFaces + 8, face);
    guest::call(c, g_base + layout::kHomeBoxDrawFaces, box);
    guest::call(c, g_base + layout::kTextString, box, layout::kHomeBoxHeading, layout::kStringText, reinterpret_cast<uint64_t>("Looking At"));
    guest::call(c, g_base + layout::kTextNumber, box, layout::kHomeBoxName, target >> 16 == kItem ? layout::kTextItemName : layout::kTextCharaName, number);
}

void install(const FeatureInstall& in) {
    g_base = in.base;
    in.hooks.add_inline(g_base + layout::kHomeBoxFilled, &hook_box);
}
}  // namespace

extern const Feature kLookAtFeature;
const Feature kLookAtFeature = {.name = "look_at", .install = &install, .game_frame = &frame};
}  // namespace nxrt::games::pkp
