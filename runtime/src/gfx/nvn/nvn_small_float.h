// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
// The floats with a 5 bit exponent that textures store: 10 and 11 bits without a sign, 16 bits with one (IEEE 754 binary16).
#pragma once

#include <cmath>
#include <cstdint>

namespace nxrt::nvn::be {

// Exponent and mant_bits of mantissa, no sign.
inline float small_float(uint32_t bits, int mant_bits) {
    const int e = static_cast<int>(bits >> mant_bits);
    const uint32_t one = 1u << mant_bits, m = bits & (one - 1);
    if (e == 31) return m ? NAN : INFINITY;
    return std::ldexp(static_cast<float>(e ? m + one : m), (e ? e : 1) - 15 - mant_bits);
}

inline float half_to_float(uint16_t h) { return std::copysign(small_float(h & 0x7fffu, 10), h & 0x8000u ? -1.0f : 1.0f); }

}  // namespace nxrt::nvn::be
