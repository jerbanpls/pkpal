// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKP2NX contributors
// Hide Screen Info (Key::HideInfo): the left stick held in for a second hides everything the game draws over the world, or shows it again.
// It uses the game's own list of reasons to hide it (layout::kHudReasons), with a reason the game never uses. So the game's own checks
// (layout::kHudAllows) follow, and menus, talks and questions, which are screens of their own, are not touched.
// Any reason of the game's, as an open menu or talk (bits 16 and 19), ends ours: it all comes back when that screen closes.
#include "core/pkp_feature.h"
#include "core/pkp_frame_time.h"
#include "core/pkp_guest.h"
#include "core/pkp_layout.h"
#include "core/pkp_settings.h"
#include "nxrt/input_source.h"
#include "nxrt/log.h"

namespace nxrt::games::pkp {
namespace {
constexpr uint64_t kStickIn = 1ull << 4;   // the left stick's click: no use of it in the world was found in the game's button table
constexpr float kHold = 1.0f;              // seconds
constexpr uint32_t kReason = 20;           // none of the game's code sets or asks for this one

uint64_t g_base;
FrameTime g_time;
float g_held;   // seconds

void frame(::Ctx* c) {
    const float before = g_held, passed = g_time.step();
    g_held = hid::sampled_buttons() & kStickIn ? g_held + passed : 0;
    const bool pressed = before < kHold && g_held >= kHold;   // once per hold
    const uint64_t ui = guest::deref(g_base + layout::kUiOwner);
    uint32_t reasons = 0;
    if (!ui || !guest::read(ui + layout::kHudReasons, reasons)) return;
    const bool hidden = reasons >> kReason & 1;
    if (!hidden && !pressed) return;

    const uint64_t state = guest::deref(g_base + layout::kGameState);
    const bool allowed = settings::live_bool(settings::Key::HideInfo) && !(reasons & layout::kHudHiding & ~(1u << kReason)) && state &&
                         guest::rd<uint32_t>(state + layout::kTripRecord) >= layout::kStageRecordReady &&   // no town is loading
                         !(guest::call(c, g_base + layout::kIsOnline, 0) & 1);
    if (hidden ? allowed && !pressed : !allowed) return;
    guest::call(c, g_base + (hidden ? layout::kHudShow : layout::kHudHide), ui, 0, kReason, 0);
    NXLOG_I("pkp", "screen info: %s (%s, the game's reasons 0x%x)", hidden ? "shown" : "hidden", pressed ? "button" : "by itself", reasons);
}

void install(const FeatureInstall& in) { g_base = in.base; }
}  // namespace

extern const Feature kHideInfoFeature;
const Feature kHideInfoFeature = {.name = "hide_info", .install = &install, .game_frame = &frame};
}  // namespace nxrt::games::pkp
