// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
// Floating point for lifted code, beyond fpexact.h.
#pragma once

#if defined(__aarch64__)
#include <arm_neon.h>
#endif

namespace nx {

// FCVTZS / FCVTZU to fixed point: the lowest `lanes` lanes of v times 2^fraction, cut towards zero; a NaN gives 0, a value outside
// I the nearest end of I. The other lanes are zero.
template <typename I, int lanes, int fraction>
NX_INLINE V128 to_fixed(const V128& v) {
#if defined(__aarch64__)   // the instruction itself; clang does not find it in the portable form
    V128 r;
    if constexpr (std::is_same_v<I, int32_t>) r = std::bit_cast<V128>(vcvtq_n_s32_f32(std::bit_cast<float32x4_t>(v), fraction));
    else if constexpr (std::is_same_v<I, uint32_t>) r = std::bit_cast<V128>(vcvtq_n_u32_f32(std::bit_cast<float32x4_t>(v), fraction));
    else if constexpr (std::is_same_v<I, int64_t>) r = std::bit_cast<V128>(vcvtq_n_s64_f64(std::bit_cast<float64x2_t>(v), fraction));
    else r = std::bit_cast<V128>(vcvtq_n_u64_f64(std::bit_cast<float64x2_t>(v), fraction));
    if constexpr (lanes * sizeof(I) <= 8) r.u64[1] = 0;
    if constexpr (lanes * sizeof(I) == 4) r.u32[1] = 0;
    return r;
#else
    using F = std::conditional_t<sizeof(I) == 4, float, double>;
    constexpr F scale = F(uint64_t(1) << (fraction - 1)) * 2;                  // exact, and so is the product unless it overflows
    constexpr I min = std::numeric_limits<I>::min(), max = std::numeric_limits<I>::max();
    constexpr F low = F(min), end = F(max / 2 + 1) * 2;                        // end: the first value above max
    F in[16 / sizeof(F)];
    I out[16 / sizeof(I)] = {};
    memcpy(in, &v, sizeof in);
#pragma clang loop vectorize(enable)
    for (int k = 0; k < lanes; k++) {
        F x = in[k] * scale;
        I inside = x > low && x < end ? I(x) : 0;                              // selections only, or the loop stays scalar
        out[k] = x >= end ? max : x <= low ? min : inside;
    }
    return std::bit_cast<V128>(out);
#endif
}

// A half as a double, a NaN bit by bit: signalling stays signalling, for the helpers that choose between NaNs.
inline double widen_half(uint16_t h) {
    uint64_t sign = uint64_t(h >> 15) << 63, exponent = h >> 10 & 31, fraction = h & 0x3ff;
    if (exponent == 0) return std::bit_cast<double>(sign | std::bit_cast<uint64_t>(double(fraction) * 0x1p-24));
    exponent = exponent == 31 ? 2047 : exponent + 1023 - 15;
    return std::bit_cast<double>(sign | exponent << 52 | fraction << 42);
}

// FMULX: infinity times zero is 2 with the product's sign.
inline float mulx(float a, float b) {
    uint32_t x = fp_bits32(a), y = fp_bits32(b);
    if ((fp_inf32b(x) && fp_zero32b(y)) || (fp_zero32b(x) && fp_inf32b(y))) return fp_from_bits32(0x40000000u | ((x ^ y) & 0x80000000u));
    return fp_mul32(a, b);
}
inline double mulx(double a, double b) {
    uint64_t x = fp_bits64(a), y = fp_bits64(b);
    if ((fp_inf64b(x) && fp_zero64b(y)) || (fp_zero64b(x) && fp_inf64b(y))) return fp_from_bits64(0x4000000000000000ull | ((x ^ y) & (1ull << 63)));
    return fp_mul64(a, b);
}

// FRECPX: the exponent inverted, the fraction cleared; a zero or subnormal gives the largest exponent, a NaN itself, quiet.
template <typename U>
inline U recpx(U v) {
    constexpr int fraction = sizeof(U) == 2 ? 10 : sizeof(U) == 4 ? 23 : 52;
    constexpr U sign = U(U(1) << (8 * sizeof(U) - 1)), exponent = U((sign - 1) >> fraction << fraction);
    if (U(v & ~sign) > exponent) return U(v | U(1) << (fraction - 1));
    if ((v & exponent) == 0) return U((v & sign) | (exponent - (U(1) << fraction)));
    return U((v & sign) | (~v & exponent));
}

// An integer with at most 53 significant bits, rounded to odd: a later rounding to a half is then as if done on the integer itself.
template <typename I>
inline I odd53(I v) {
    if (v < (I(1) << 53) && (std::is_unsigned_v<I> || v > -(int64_t(1) << 53))) return v;
    return I((v >> 11 | ((v & 2047) != 0)) * 2048);
}

// FCVTXN: double to single, rounded to odd.
inline float narrow_to_odd(double v) {
    float nearest = fp_d2s(v);
    if (v != v || double(nearest) == v) return nearest;
    uint32_t bits = fp_bits32(nearest) - (fp_abs64(nearest) > fp_abs64(v));   // cut towards zero ...
    return fp_from_bits32(bits | 1);                                          // ... and mark the lost bits
}

}  // namespace nx
