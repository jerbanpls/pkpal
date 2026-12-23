// SPDX-License-Identifier: GPL-3.0-or-later
// Test tool: the world-server Gate 0 spikes G0.1 / G0.6 (pkp_ws_probe.cpp). Off unless NXRT_WS_PROBE is set. Only built with
// NXRT_TESTTOOLS (the table in pkp_game.cpp).
#pragma once
#include "core/pkp_feature.h"

namespace nxrt::games::pkp {

extern const Feature kWsProbeFeature;

}  // namespace nxrt::games::pkp
