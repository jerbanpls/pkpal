// SPDX-License-Identifier: GPL-3.0-or-later
// Building Time Skip (a button of the Cheats tab): skips the build time of every building whose construction has
// started (materials in, residents there, Start chosen) in place.
// Replaces the Y-Y skip.
#pragma once
#include <cstdint>

#include "core/pkp_feature.h"

namespace nxrt::games::pkp::skip_build {

// Game thread (the Settings screen's store hook). True when the build time of at least one building was skipped (one with no builder
// at work finishes as soon as one is). Refuses (false) on a Link Play visitor, at the title, on game 2.0.1a; leaves alone every
// building that has not started. Every record is logged.
bool finish_all(::Ctx* c);

// The last finish_all's result in a few words for the row ("Done", "Done; needs a builder", "Not started yet", "Already finishing",
// "Nothing being built", "Host only", "No change"). Game thread.
const char* result_text();

extern const Feature kSkipBuildFeature;

}  // namespace nxrt::games::pkp::skip_build
