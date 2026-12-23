// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
// CRC32 and CRC32C as the instructions of the same name compute them: the running value goes in and comes out as it is, without
// a start value or a final inversion.
#pragma once

namespace nx {

#if defined(__ARM_FEATURE_CRC32)

template <typename T>
NX_INLINE uint32_t crc32(uint32_t crc, T data) {
    if constexpr (sizeof(T) == 1) return __builtin_arm_crc32b(crc, data);
    else if constexpr (sizeof(T) == 2) return __builtin_arm_crc32h(crc, data);
    else if constexpr (sizeof(T) == 4) return __builtin_arm_crc32w(crc, data);
    else return __builtin_arm_crc32d(crc, data);
}
template <typename T>
NX_INLINE uint32_t crc32c(uint32_t crc, T data) {
    if constexpr (sizeof(T) == 1) return __builtin_arm_crc32cb(crc, data);
    else if constexpr (sizeof(T) == 2) return __builtin_arm_crc32ch(crc, data);
    else if constexpr (sizeof(T) == 4) return __builtin_arm_crc32cw(crc, data);
    else return __builtin_arm_crc32cd(crc, data);
}

#else

// at[n][b]: what byte b does to the checksum when n more bytes follow it in the same step
struct CrcTable {
    uint32_t at[8][256];
};

consteval CrcTable crc_table(uint32_t reversed_polynomial) {
    CrcTable t{};
    for (uint32_t b = 0; b < 256; b++) {
        uint32_t v = b;
        for (int bit = 0; bit < 8; bit++) v = (v >> 1) ^ (v & 1 ? reversed_polynomial : 0);
        t.at[0][b] = v;
    }
    for (int n = 1; n < 8; n++)
        for (int b = 0; b < 256; b++) t.at[n][b] = (t.at[n - 1][b] >> 8) ^ t.at[0][t.at[n - 1][b] & 0xff];
    return t;
}

inline constexpr CrcTable crc32_table = crc_table(0xedb88320);
inline constexpr CrcTable crc32c_table = crc_table(0x82f63b78);

template <typename T>
inline uint32_t crc_step(const CrcTable& table, uint32_t crc, T data) {
    constexpr int size = sizeof(T);
    uint64_t in = data ^ uint64_t(crc);
    uint32_t out = 0;
    if constexpr (size < 4) out = crc >> 8 * size;
#pragma clang loop unroll(full)
    for (int n = 0; n < size; n++) out ^= table.at[size - 1 - n][(in >> 8 * n) & 0xff];
    return out;
}

template <typename T>
inline uint32_t crc32(uint32_t crc, T data) { return crc_step(crc32_table, crc, data); }
template <typename T>
inline uint32_t crc32c(uint32_t crc, T data) { return crc_step(crc32c_table, crc, data); }

#endif

}  // namespace nx
