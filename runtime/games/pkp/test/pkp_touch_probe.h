// SPDX-License-Identifier: GPL-3.0-or-later
// Test tool: the game layer's answer to the test tooling's "x" lines (nxrt/tt.h set_line_handler, the scripted fingers' FIFO), so a
// headless touch test can do what has no finger gesture yet (pkp_touch_probe.cpp). Only built with NXRT_TESTTOOLS (the table in
// pkp_game.cpp).
#pragma once
#include "core/pkp_feature.h"

namespace nxrt::games::pkp {

extern const Feature kTouchProbeFeature;

}  // namespace nxrt::games::pkp
