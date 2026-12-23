// SPDX-License-Identifier: GPL-3.0-or-later
// Game layer: the parallel job pool wakes only the workers it needs on phones (pkp_job_pool.cpp).
#pragma once
#include "core/pkp_feature.h"

namespace nxrt::games::pkp {

extern const Feature kJobPoolFeature;

}  // namespace nxrt::games::pkp
