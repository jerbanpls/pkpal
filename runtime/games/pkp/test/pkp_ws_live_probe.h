// SPDX-License-Identifier: GPL-3.0-or-later
// Test tool: the world-server Gate 0 spikes G0.4 parts 2-3 (a story / ability flag and a creature driven from outside a running
// client) and G0.5 (a client with its sim systems off) (pkp_ws_live_probe.cpp). Off unless NXRT_WS_LIVE is set. Only built with
// NXRT_TESTTOOLS (the table in pkp_game.cpp).
#pragma once
#include "core/pkp_feature.h"

namespace nxrt::games::pkp {

extern const Feature kWsLiveProbeFeature;

}  // namespace nxrt::games::pkp
