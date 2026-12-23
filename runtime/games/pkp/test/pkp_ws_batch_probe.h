// SPDX-License-Identifier: GPL-3.0-or-later
// Test tool: the world-server P2d runtime batch (growth tick, session mask bits on a client, first-visit area entry, leave to the title,
// resident churn on a server, resident action starts) (pkp_ws_batch_probe.cpp). Off unless NXRT_WS_BATCH is set. Only built with
// NXRT_TESTTOOLS (the table in pkp_game.cpp).
#pragma once
#include "core/pkp_feature.h"

namespace nxrt::games::pkp {

extern const Feature kWsBatchProbeFeature;

}  // namespace nxrt::games::pkp
