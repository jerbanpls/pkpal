// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
// AES, SHA-1, SHA-256 and the 64-bit carry-less product as the instructions compute them: with the host's own instructions where
// the build may use them, else portable. Vectors go by value, so that no register of a lifted function needs an address.
#pragma once

#if defined(__ARM_FEATURE_AES) || defined(__ARM_FEATURE_SHA2)
#include <arm_neon.h>
#endif

namespace nx {

using Bytes = uint8_t __attribute__((vector_size(16)));
using Words = uint32_t __attribute__((vector_size(16)));
using Doubles = uint64_t __attribute__((vector_size(16)));

// ---- carry-less product

#if defined(__ARM_FEATURE_AES)
NX_INLINE Doubles carryless(uint64_t a, uint64_t b) { return (Doubles)vmull_p64(a, b); }
#elif defined(__PCLMUL__)
NX_INLINE Doubles carryless(uint64_t a, uint64_t b) {
    using Long = long long __attribute__((vector_size(16)));
    return (Doubles)__builtin_ia32_pclmulqdq128((Long)Doubles{a, 0}, (Long)Doubles{b, 0}, 0);
}
#else
// The lower 64 bits, by ordinary products. Each factor is cut into four parts that use every fourth bit only. A column of a
// product then sums at most 15 ones, which stay below the next used bit, or 16 at the top, where the carry leaves the word.
inline uint64_t carryless_low(uint64_t a, uint64_t b) {
    constexpr uint64_t every_fourth = 0x1111111111111111ull;
    uint64_t r = 0;
#pragma clang loop unroll(full)
    for (int column = 0; column < 4; column++) {
        uint64_t sum = 0;
#pragma clang loop unroll(full)
        for (int n = 0; n < 4; n++) sum ^= (a & every_fourth << n) * (b & every_fourth << ((column - n) & 3));
        r |= sum & every_fourth << column;
    }
    return r;
}
// Without carries the product of the mirrored factors is the mirrored product: 127 bits, hence the shift.
inline Doubles carryless(uint64_t a, uint64_t b) {
    uint64_t mirrored = carryless_low(__builtin_bitreverse64(a), __builtin_bitreverse64(b));
    return Doubles{carryless_low(a, b), __builtin_bitreverse64(mirrored) >> 1};
}
#endif

// ---- AES

#if defined(__ARM_FEATURE_AES)
NX_INLINE Bytes aese(Bytes state, Bytes key) { return (Bytes)vaeseq_u8((uint8x16_t)state, (uint8x16_t)key); }
NX_INLINE Bytes aesd(Bytes state, Bytes key) { return (Bytes)vaesdq_u8((uint8x16_t)state, (uint8x16_t)key); }
NX_INLINE Bytes aesmc(Bytes state) { return (Bytes)vaesmcq_u8((uint8x16_t)state); }
NX_INLINE Bytes aesimc(Bytes state) { return (Bytes)vaesimcq_u8((uint8x16_t)state); }
#elif defined(__AES__)
// The host adds the key last, the guest first: the host gets a key of zeros.
using AesState = long long __attribute__((vector_size(16)));
NX_INLINE Bytes aese(Bytes state, Bytes key) { return (Bytes)__builtin_ia32_aesenclast128((AesState)(state ^ key), AesState{}); }
NX_INLINE Bytes aesd(Bytes state, Bytes key) { return (Bytes)__builtin_ia32_aesdeclast128((AesState)(state ^ key), AesState{}); }
// A whole round after the inverse of its other two steps.
NX_INLINE Bytes aesmc(Bytes state) {
    return (Bytes)__builtin_ia32_aesenc128(__builtin_ia32_aesdeclast128((AesState)state, AesState{}), AesState{});
}
NX_INLINE Bytes aesimc(Bytes state) { return (Bytes)__builtin_ia32_aesimc128((AesState)state); }
#else
struct AesBoxes {
    uint8_t forward[256], inverse[256];
};

consteval AesBoxes aes_boxes() {
    // powers of 3, which run through every value but 0; the inverse of 3^n is 3^(255 - n)
    uint8_t power[256] = {1};
    for (int n = 1; n < 256; n++) {
        int p = power[n - 1];
        power[n] = uint8_t(p ^ (p << 1) ^ (p & 0x80 ? 0x11b : 0));
    }
    AesBoxes t{};
    auto pair = [&t](uint8_t in, uint8_t reciprocal) {
        uint8_t out = 0x63 ^ reciprocal;
        for (int n = 1; n <= 4; n++) out ^= __builtin_rotateleft8(reciprocal, n);
        t.forward[in] = out;
        t.inverse[out] = in;
    };
    pair(0, 0);
    for (int n = 0; n < 255; n++) pair(power[n], power[255 - n]);
    return t;
}

inline constexpr AesBoxes aes_box = aes_boxes();

// ShiftRows and SubBytes in one. Byte n comes from byte Step * n of the state: 5 to shift the rows, 13 to shift them back.
template <int Step>
inline Bytes aes_substitute(const uint8_t (&box)[256], Bytes state) {
    Doubles r;
#pragma clang loop unroll(full)
    for (int part = 0; part < 2; part++) {
        uint64_t half = 0;
#pragma clang loop unroll(full)
        for (int n = 0; n < 8; n++) half |= uint64_t(box[state[Step * (8 * part + n) % 16]]) << 8 * n;
        r[part] = half;
    }
    return (Bytes)r;
}

NX_INLINE Bytes aes_double(Bytes v) { return (v << 1) ^ ((Bytes)(v > 0x7f) & 0x1b); }

// Every column turned by Count bytes.
template <int Count>
NX_INLINE Bytes aes_turn(Bytes v) { return (Bytes)(((Words)v >> 8 * Count) | ((Words)v << (32 - 8 * Count))); }

inline Bytes aese(Bytes state, Bytes key) { return aes_substitute<5>(aes_box.forward, state ^ key); }
inline Bytes aesd(Bytes state, Bytes key) { return aes_substitute<13>(aes_box.inverse, state ^ key); }

// 2a + 3b + c + d = b + 2(a + b) + (c + d), for a column a b c d from each of its bytes on
inline Bytes aesmc(Bytes state) {
    Bytes next = aes_turn<1>(state), sum = state ^ next;
    return next ^ aes_double(sum) ^ aes_turn<2>(sum);
}
// The inverse matrix is the forward one times 5a + 4c.
inline Bytes aesimc(Bytes state) { return aesmc(state ^ aes_double(aes_double(state ^ aes_turn<2>(state)))); }
#endif

// ---- SHA-1 and SHA-256: four rounds a step; wk = message words with the round constants already added

#if defined(__ARM_FEATURE_SHA2)
using ArmWords = uint32x4_t;
NX_INLINE Words sha1c(Words abcd, uint32_t e, Words wk) { return (Words)vsha1cq_u32((ArmWords)abcd, e, (ArmWords)wk); }
NX_INLINE Words sha1p(Words abcd, uint32_t e, Words wk) { return (Words)vsha1pq_u32((ArmWords)abcd, e, (ArmWords)wk); }
NX_INLINE Words sha1m(Words abcd, uint32_t e, Words wk) { return (Words)vsha1mq_u32((ArmWords)abcd, e, (ArmWords)wk); }
NX_INLINE Words sha1su0(Words d, Words n, Words m) { return (Words)vsha1su0q_u32((ArmWords)d, (ArmWords)n, (ArmWords)m); }
NX_INLINE Words sha1su1(Words d, Words n) { return (Words)vsha1su1q_u32((ArmWords)d, (ArmWords)n); }
NX_INLINE Words sha256h(Words abcd, Words efgh, Words wk) {
    return (Words)vsha256hq_u32((ArmWords)abcd, (ArmWords)efgh, (ArmWords)wk);
}
NX_INLINE Words sha256h2(Words efgh, Words abcd, Words wk) {
    return (Words)vsha256h2q_u32((ArmWords)efgh, (ArmWords)abcd, (ArmWords)wk);
}
NX_INLINE Words sha256su0(Words d, Words n) { return (Words)vsha256su0q_u32((ArmWords)d, (ArmWords)n); }
NX_INLINE Words sha256su1(Words d, Words n, Words m) { return (Words)vsha256su1q_u32((ArmWords)d, (ArmWords)n, (ArmWords)m); }
#else
template <int Count>
NX_INLINE Words rotate_right(Words v) { return (v >> Count) | (v << (32 - Count)); }

NX_INLINE Words sha1su0(Words d, Words n, Words m) { return d ^ __builtin_shufflevector(d, n, 2, 3, 4, 5) ^ m; }
NX_INLINE Words sha1su1(Words d, Words n) {
    Words t = d ^ __builtin_shufflevector(n, Words{}, 1, 2, 3, 4);
    return rotate_right<31>(t) ^ rotate_right<30>(__builtin_shufflevector(t, Words{}, 4, 4, 4, 0));  // word 3 needs the new word 0
}
NX_INLINE Words sha256su0(Words d, Words n) {
    Words t = __builtin_shufflevector(d, n, 1, 2, 3, 4);
    return d + (rotate_right<7>(t) ^ rotate_right<18>(t) ^ (t >> 3));
}
NX_INLINE Words sha256_mix(Words t) { return rotate_right<17>(t) ^ rotate_right<19>(t) ^ (t >> 10); }
NX_INLINE Words sha256su1(Words d, Words n, Words m) {
    Words r = d + __builtin_shufflevector(n, m, 1, 2, 3, 4) + sha256_mix(__builtin_shufflevector(m, Words{}, 2, 3, 4, 4));
    return r + sha256_mix(__builtin_shufflevector(r, Words{}, 4, 4, 0, 1));  // words 2 and 3 need the new 0 and 1
}

#if defined(__SHA__)
using ShaWords = int __attribute__((vector_size(16)));
NX_INLINE Words reversed(Words v) { return __builtin_shufflevector(v, v, 3, 2, 1, 0); }

// The host keeps word 0 at the top, takes e within the first message word and adds the round constant itself.
template <int Function>
NX_INLINE Words sha1_rounds(Words abcd, uint32_t e, Words wk, uint32_t constant) {
    Words message = wk - constant + Words{e};
    return reversed((Words)__builtin_ia32_sha1rnds4((ShaWords)reversed(abcd), (ShaWords)reversed(message), Function));
}
NX_INLINE Words sha1c(Words abcd, uint32_t e, Words wk) { return sha1_rounds<0>(abcd, e, wk, 0x5a827999); }
NX_INLINE Words sha1p(Words abcd, uint32_t e, Words wk) { return sha1_rounds<1>(abcd, e, wk, 0x6ed9eba1); }
NX_INLINE Words sha1m(Words abcd, uint32_t e, Words wk) { return sha1_rounds<2>(abcd, e, wk, 0x8f1bbcdc); }

// The host does two rounds a step on the halves f e b a and h g d c; the first becomes the second.
struct Sha256Halves {
    ShaWords before, after;
};
NX_INLINE Sha256Halves sha256_rounds(Words abcd, Words efgh, Words wk) {
    ShaWords feba = (ShaWords)__builtin_shufflevector(abcd, efgh, 5, 4, 1, 0);
    ShaWords hgdc = (ShaWords)__builtin_shufflevector(abcd, efgh, 7, 6, 3, 2);
    ShaWords middle = __builtin_ia32_sha256rnds2(hgdc, feba, (ShaWords)wk);
    return {middle, __builtin_ia32_sha256rnds2(feba, middle, (ShaWords)__builtin_shufflevector(wk, wk, 2, 3, 2, 3))};
}
NX_INLINE Words sha256h(Words abcd, Words efgh, Words wk) {
    Sha256Halves r = sha256_rounds(abcd, efgh, wk);
    return (Words)__builtin_shufflevector(r.after, r.before, 3, 2, 7, 6);
}
NX_INLINE Words sha256h2(Words efgh, Words abcd, Words wk) {
    Sha256Halves r = sha256_rounds(abcd, efgh, wk);
    return (Words)__builtin_shufflevector(r.after, r.before, 1, 0, 5, 4);
}
#else
NX_INLINE uint32_t sha_choose(uint32_t x, uint32_t y, uint32_t z) { return ((y ^ z) & x) ^ z; }
NX_INLINE uint32_t sha_majority(uint32_t x, uint32_t y, uint32_t z) { return (x & y) | ((x | y) & z); }
NX_INLINE uint32_t sha_parity(uint32_t x, uint32_t y, uint32_t z) { return x ^ y ^ z; }

template <uint32_t (*Function)(uint32_t, uint32_t, uint32_t)>
inline Words sha1_rounds(Words abcd, uint32_t e, Words wk) {
    uint32_t a = abcd[0], b = abcd[1], c = abcd[2], d = abcd[3];
#pragma clang loop unroll(full)
    for (int n = 0; n < 4; n++) {
        uint32_t next = __builtin_rotateleft32(a, 5) + Function(b, c, d) + e + wk[n];
        e = d, d = c, c = __builtin_rotateleft32(b, 30), b = a, a = next;
    }
    return Words{a, b, c, d};
}
NX_INLINE Words sha1c(Words abcd, uint32_t e, Words wk) { return sha1_rounds<sha_choose>(abcd, e, wk); }
NX_INLINE Words sha1p(Words abcd, uint32_t e, Words wk) { return sha1_rounds<sha_parity>(abcd, e, wk); }
NX_INLINE Words sha1m(Words abcd, uint32_t e, Words wk) { return sha1_rounds<sha_majority>(abcd, e, wk); }

template <bool First>
inline Words sha256_rounds(Words abcd, Words efgh, Words wk) {
    uint32_t a = abcd[0], b = abcd[1], c = abcd[2], d = abcd[3], e = efgh[0], f = efgh[1], g = efgh[2], h = efgh[3];
#pragma clang loop unroll(full)
    for (int n = 0; n < 4; n++) {
        uint32_t s1 = __builtin_rotateright32(e, 6) ^ __builtin_rotateright32(e, 11) ^ __builtin_rotateright32(e, 25);
        uint32_t s0 = __builtin_rotateright32(a, 2) ^ __builtin_rotateright32(a, 13) ^ __builtin_rotateright32(a, 22);
        uint32_t t = h + s1 + sha_choose(e, f, g) + wk[n];
        h = g, g = f, f = e, e = d + t;
        d = c, c = b, b = a, a = t + s0 + sha_majority(b, c, d);
    }
    return First ? Words{a, b, c, d} : Words{e, f, g, h};
}
NX_INLINE Words sha256h(Words abcd, Words efgh, Words wk) { return sha256_rounds<true>(abcd, efgh, wk); }
NX_INLINE Words sha256h2(Words efgh, Words abcd, Words wk) { return sha256_rounds<false>(abcd, efgh, wk); }
#endif
#endif

}  // namespace nx
