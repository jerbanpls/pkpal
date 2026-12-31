// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKP2NX contributors
// Undo Last Block (pkp_undo.cpp).
#pragma once
#include "core/pkp_feature.h"

namespace nxrt::games::pkp::undo {

// Game thread (the Settings screen's store hook). Takes back the last block the player placed or broke; false when it did not.
bool last_block(::Ctx* c);

// What the last last_block did, in a few words for the row.
const char* result_text();

extern const Feature kUndoFeature;

}  // namespace nxrt::games::pkp::undo
