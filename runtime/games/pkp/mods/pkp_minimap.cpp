// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKP2NX contributors
// Minimap (Key::Minimap): the town map of the pause menu, shown in the world too. It is a part of the world HUD (element 0x17, class 0x76)
// that is up all the time and does nothing until the pause menu is open. Each frame 0x107645c writes "the menu is open" to the map's
// + kMapWanted, and 0x10766c8 then opens, updates or closes the map by it. The one hook sits between the two and says yes for the world.
// All the rest is the game's: the picture is drawn once each time the map opens (0x1166de0), the marks move every frame, and there is
// none inside a room, as in the pause menu.
// It goes with the HUD (kHudAllows). A menu opens the map anew, at its own place, once ours is closed.
// In the world it sits higher than in the menu, where it would cover the item pouch and the button list.
#include <cmath>
#include <cstring>

#include "core/pkp_feature.h"
#include "core/pkp_guest.h"
#include "core/pkp_layout.h"
#include "core/pkp_settings.h"
#include "nxrt/log.h"

namespace nxrt::games::pkp {
namespace {
constexpr uint64_t kMapFrame = M(0x1076448);     // mov x0, x19 between the two calls; x19 the map
constexpr uint64_t kMapState = 0xa4, kMapWanted = 0xc4;   // u32: 0 closed, 1 the picture is drawn, 2 opens, 3 open, 4 and 5 close; u8
constexpr uint64_t kPanePosition = M(0xb53ba0);  // (widget, element) -> x0, x1: f32 x, y (up), z in screen pixels
constexpr uint64_t kPaneMove = M(0xb5d1c0);      // (widget + 0x30, element, f32[3], 1, 0)
constexpr uint64_t kScreenHeight = M(0xec380);   // () -> u32
constexpr uint32_t kAll = 1;                     // the pane that holds all others; the game writes the place of its parent, 0, each frame
constexpr float kRaise = 210.0f / 1080;          // of the screen's height: between the Nearby Habitats box and the button list

uint64_t g_base;
bool g_up;                // the map in the world is ours
float g_put, g_by;        // the height we gave it last, and how much of it is ours

// Raises the map, or puts it back. The game may have placed it anew since (a new HUD), so what counts is where it is now.
void place(::Ctx* c, uint64_t map, bool up) {
    ::Ctx after;
    const uint64_t xy = guest::call_nf<2, 0>(c, g_base + kPanePosition, {map, kAll}, {}, &after);
    float at[3];
    std::memcpy(at, &xy, 8);
    std::memcpy(&at[2], &after.x[1], 4);
    const bool raised = g_up && std::fabs(at[1] - g_put) < 1.0f;
    if (raised != up) {
        if (up) g_by = kRaise * static_cast<uint32_t>(guest::call(c, g_base + kScreenHeight, 0));
        g_put = at[1] += up ? g_by : -g_by;
        guest::call(c, g_base + kPaneMove, map + layout::kWidgetPlayerArg, kAll, reinterpret_cast<uint64_t>(at), 1, 0);
    }
    g_up = up;
}

bool allowed(::Ctx* c) {
    if (!settings::live_bool(settings::Key::Minimap)) return false;
    const uint64_t state = guest::deref(g_base + layout::kGameState);
    return state && guest::rd<uint32_t>(state + layout::kTripRecord) >= layout::kStageRecordReady &&   // no town is loading
           guest::call(c, g_base + layout::kHudAllows, 0) & 1 && !(guest::call(c, g_base + layout::kIsOnline, 0) & 1);
}

void hook_map_frame(::Ctx* c, uint64_t, void*) {
    if (!g_up && !settings::live_bool(settings::Key::Minimap)) return;   // off: the game's own
    const uint64_t map = c->x[19];
    if (guest::call(c, g_base + layout::kWidgetPlayer, map + layout::kWidgetPlayerArg) & 0xff) return;   // the second player's
    const bool show = allowed(c), closed = guest::rd<uint32_t>(map + kMapState) == 0;
    if (!g_up && (!show || !closed || guest::rd<uint8_t>(map + kMapWanted))) return;   // the pause menu's map, or none
    if (closed && g_up != show) NXLOG_I("pkp", "minimap: %s", show ? "on" : "off");
    if (closed || show) place(c, map, show);
    if (closed && !show) return;
    guest::wr<uint8_t>(map + kMapWanted, show);
}

void install(const FeatureInstall& in) {
    g_base = in.base;
    in.hooks.add_inline(in.base + kMapFrame, &hook_map_frame);
}
}  // namespace

extern const Feature kMinimapFeature;
const Feature kMinimapFeature = {.name = "minimap", .install = &install};
}  // namespace nxrt::games::pkp
