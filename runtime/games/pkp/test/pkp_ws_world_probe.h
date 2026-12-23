// SPDX-License-Identifier: GPL-3.0-or-later
// Test tool: the world-server Gate 0 spikes G0.3 (saves, snapshot boot, area move) and G0.4 (a block written into a running client)
// (pkp_ws_world_probe.cpp). Off unless NXRT_WS_WORLD is set. Only built with NXRT_TESTTOOLS (the table in pkp_game.cpp).
#pragma once
#include "core/pkp_feature.h"

namespace nxrt::games::pkp {

extern const Feature kWsWorldProbeFeature;

}  // namespace nxrt::games::pkp
