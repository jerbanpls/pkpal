// SPDX-License-Identifier: GPL-3.0-or-later
#include "nxrt/gfx_tuning.h"

#include <algorithm>

#include "nxrt/config.h"

namespace nxrt::gfx {

Tuning& tuning() {
    static Tuning t;
    return t;
}

float shadow_map_scale() {
    static const float trim = static_cast<float>(std::clamp(config_get_double("gfx", "shadow_map_scale", 1.0), 0.25, 1.0));
    return tuning().shadow_scale.load(std::memory_order_relaxed) * trim;
}

}  // namespace nxrt::gfx
