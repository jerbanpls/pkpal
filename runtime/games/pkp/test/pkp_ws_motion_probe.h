// SPDX-License-Identifier: GPL-3.0-or-later
// Test tool: the world-server P2c motion spike (how a client with the resident update skipped shows a server-driven creature walking
// or standing) (pkp_ws_motion_probe.cpp). Off unless NXRT_WS_MOTION is set. Only built with NXRT_TESTTOOLS (the table in pkp_game.cpp).
#pragma once
#include "core/pkp_feature.h"

namespace nxrt::games::pkp {

extern const Feature kWsMotionProbeFeature;

}  // namespace nxrt::games::pkp
