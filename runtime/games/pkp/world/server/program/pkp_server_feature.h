// SPDX-License-Identifier: GPL-3.0-or-later
// Dedicated world server feature (recompia-server): runs world/server/* + console headless with zero solo or client code linked.
#pragma once
#include <string>
#include "core/pkp_feature.h"

namespace nxrt::games::pkp {

extern const Feature kServerFeature;
#if NXRT_TESTTOOLS
int server_player_count();
std::string server_queue_tp(unsigned slot, const float pos[3], float heading);
#endif

}  // namespace nxrt::games::pkp
