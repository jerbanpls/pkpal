// SPDX-License-Identifier: GPL-3.0-or-later
// Real seconds for a feature that waits or measures a held button once a frame: a count of frames is right at one frame rate only.
#pragma once
#include <algorithm>

#include "nxrt/qpc.h"

namespace nxrt::games::pkp {

class FrameTime {
public:
    // Seconds since the last call, at most 0.1: a stalled frame, or a time without calls, does not pass for a wait.
    float step() {
        const double now = qpc::seconds(), passed = now - last_;
        last_ = now;
        return static_cast<float>(std::clamp(passed, 0.0, 0.1));
    }

private:
    double last_ = 0;
};

}  // namespace nxrt::games::pkp
