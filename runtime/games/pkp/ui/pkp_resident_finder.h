// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKP2NX contributors
// Resident Finder (pkp_resident_finder.cpp). Setting: Key::ResidentFinder ([pkp] "resident_finder"); single player only.
#pragma once
#include "core/pkp_feature.h"

namespace nxrt::games::pkp::resident_finder {

extern const Feature kResidentFinderFeature;

// The row's text: where the resident was when the map was last drawn, or null while none is chosen. Any thread.
const char* status();

}  // namespace nxrt::games::pkp::resident_finder
