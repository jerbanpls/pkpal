// SPDX-License-Identifier: GPL-3.0-or-later
// Bigger Portal Pod (pkp_portal_pod.cpp).
#pragma once
#include "core/pkp_feature.h"

namespace nxrt::games::pkp {
extern const Feature kPortalPodFeature;
// The slots of the shared store behind the Pod's own 80: pages 5 to 7. No container type owns them.
inline constexpr uint32_t kPodMoreFirst = 1388, kPodMoreSlots = 60;
}
