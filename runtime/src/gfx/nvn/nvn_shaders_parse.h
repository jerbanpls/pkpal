// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
// Shared by the nvn_shaders*.cpp files. Not for other files.
#pragma once

#include <cstdint>
#include <cstring>

#include "nvn_shaders.h"

namespace nxrt::nvn::be {

// The little-endian 32-bit number at p, any alignment (all hosts are little-endian).
inline uint32_t rd32(const uint8_t* p) {
    uint32_t v;
    std::memcpy(&v, p, sizeof v);
    return v;
}

// Fills b.origin from the name the translator gave the variable or, for a block without such a name, from its set and binding.
void name_origin(ShaderResource& b, StageKind stage);

}  // namespace nxrt::nvn::be
