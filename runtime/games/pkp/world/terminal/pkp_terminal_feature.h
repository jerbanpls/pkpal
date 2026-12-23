// SPDX-License-Identifier: GPL-3.0-or-later
// Clean-room terminal client feature (recompia-world): connects to recompia-server and drives only kept display/apply modules.
#pragma once
#include "core/pkp_feature.h"

namespace nxrt::games::pkp {

extern const Feature kTerminalClientFeature;
#if NXRT_TESTTOOLS
int terminal_client_member();
#endif

}  // namespace nxrt::games::pkp
