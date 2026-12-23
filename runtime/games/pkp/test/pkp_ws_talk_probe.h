// SPDX-License-Identifier: GPL-3.0-or-later
// Test tool: the world-server Gate 0 event-lane spike (concurrent talks; pkp_ws_talk_probe.cpp). Off unless NXRT_WS_TALK is set.
// Only built with NXRT_TESTTOOLS (the table in pkp_game.cpp).
#pragma once
#include "core/pkp_feature.h"

namespace nxrt::games::pkp {

extern const Feature kWsTalkProbeFeature;

}  // namespace nxrt::games::pkp
