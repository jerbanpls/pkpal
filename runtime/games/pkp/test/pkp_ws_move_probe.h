// SPDX-License-Identifier: GPL-3.0-or-later
// Test tool: the world-server Gate 0 spike G0.7 (local walking with server-run actions; pkp_ws_move_probe.cpp). Off unless
// NXRT_WS_MOVE is set. Only built with NXRT_TESTTOOLS (the table in pkp_game.cpp).
#pragma once
#include "core/pkp_feature.h"

namespace nxrt::games::pkp {

extern const Feature kWsMoveProbeFeature;

}  // namespace nxrt::games::pkp
