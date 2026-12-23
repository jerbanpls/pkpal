// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
// SHA-1 as in FIPS 180-4, once portable and once with the processor's SHA instructions (x86-64 SHA extensions, ARMv8 SHA-1). The digests
// name stored shaders, so every way must give the same one. The program is built for plain x86-64 / ARMv8: only the functions
// marked NX_SHA_* use the extra instructions, and pick_compress asks the processor before it chooses them.
#include "nvn_sha1.h"

#include <algorithm>
#include <bit>
#include <cstring>
#include <utility>

#if defined(__x86_64__)
#include <immintrin.h>
#include <intrin.h>
#define NX_SHA_TARGET __attribute__((target("sha,ssse3,sse4.1")))
#elif defined(__aarch64__) && (defined(__linux__) || defined(__APPLE__))
#include <arm_neon.h>
#if defined(__linux__)
#include <asm/hwcap.h>
#include <sys/auxv.h>
#endif
#if defined(__clang__)
#define NX_SHA_TARGET __attribute__((target("sha2")))
#else
#define NX_SHA_TARGET __attribute__((target("+crypto")))
#endif
#endif
#define NX_SHA_INLINE NX_SHA_TARGET __attribute__((always_inline)) inline

namespace nxrt::nvn::be {
namespace {

static_assert(std::endian::native == std::endian::little);

constexpr size_t kBlock = 64;
constexpr size_t kLengthAt = kBlock - 8;   // the padded message ends with its length in bits
constexpr uint32_t kRoundConstant[4] = {0x5A827999, 0x6ED9EBA1, 0x8F1BBCDC, 0xCA62C1D6};   // one for each 20 rounds

using Compress = void (*)(uint32_t state[5], const uint8_t* blocks, size_t count);

// ---- portable ---------------------------------------------------------------------------------------------------------------
// The standard's five working variables are five neighbours of one row: each round adds a word to it, and the words it moves from b to c get
// their 30-bit turn when they are read (so c, d and e go into the row turned back). All indices are constants: the row lives in registers.
template <size_t T>
__attribute__((always_inline)) inline void round(uint32_t (&row)[85], uint32_t (&w)[80]) {
    if constexpr (T >= 16) w[T] = std::rotl(w[T - 3] ^ w[T - 8] ^ w[T - 14] ^ w[T - 16], 1);
    const uint32_t b = row[T + 3], c = std::rotl(row[T + 2], 30), d = std::rotl(row[T + 1], 30), e = std::rotl(row[T], 30);
    uint32_t mix = b ^ c ^ d;                                 // Parity
    if constexpr (T < 20) mix = d ^ (b & (c ^ d));            // Ch
    if constexpr (T / 20 == 2) mix = (b & c) | (d & (b | c));  // Maj
    row[T + 5] = std::rotl(row[T + 4], 5) + mix + e + kRoundConstant[T / 20] + w[T];
}

template <size_t... T>
void compress_block(uint32_t state[5], const uint8_t* block, std::index_sequence<T...>) {
    uint32_t row[85], w[80];
    std::memcpy(w, block, kBlock);
    for (int i = 0; i < 16; ++i) w[i] = __builtin_bswap32(w[i]);
    for (int i = 0; i < 5; ++i) row[4 - i] = i < 2 ? state[i] : std::rotr(state[i], 30);
    (round<T>(row, w), ...);
    for (int i = 0; i < 5; ++i) state[i] += i < 2 ? row[84 - i] : std::rotl(row[84 - i], 30);
}

void compress_portable(uint32_t state[5], const uint8_t* blocks, size_t count) {
    for (; count; --count, blocks += kBlock) compress_block(state, blocks, std::make_index_sequence<80>{});
}

// ---- with SHA instructions: 20 groups of four rounds ---------------------------------------------------------------------------
#if defined(NX_SHA_TARGET)
#if defined(__x86_64__)

// `a` and the earliest message word are in the highest lane. The instructions take e from the a of four rounds before (sha1nexte).
struct Lanes {
    __m128i abcd, before;   // now, and as it was before the last group
    __m128i w[4];           // the last 16 message words
};

template <size_t G>
NX_SHA_INLINE void group(Lanes& s, const uint8_t* block) {
    __m128i& w = s.w[G % 4];
    if constexpr (G < 4) {
        const __m128i reverse = _mm_set_epi64x(0x0001020304050607, 0x08090A0B0C0D0E0F);
        w = _mm_shuffle_epi8(_mm_loadu_si128(reinterpret_cast<const __m128i*>(block + 16 * G)), reverse);
    } else {
        w = _mm_sha1msg2_epu32(_mm_xor_si128(_mm_sha1msg1_epu32(w, s.w[(G + 1) % 4]), s.w[(G + 2) % 4]), s.w[(G + 3) % 4]);
    }
    const __m128i e_w = G == 0 ? _mm_add_epi32(s.before, w) : _mm_sha1nexte_epu32(s.before, w);   // group 0: `before` holds e itself
    s.before = s.abcd;
    s.abcd = _mm_sha1rnds4_epu32(s.abcd, e_w, G / 5);
}

template <size_t... G>
NX_SHA_INLINE void groups(Lanes& s, const uint8_t* block, std::index_sequence<G...>) {
    (group<G>(s, block), ...);
}

NX_SHA_TARGET void compress_hardware(uint32_t state[5], const uint8_t* blocks, size_t count) {
    constexpr int kReverse = _MM_SHUFFLE(0, 1, 2, 3);
    __m128i abcd = _mm_shuffle_epi32(_mm_loadu_si128(reinterpret_cast<const __m128i*>(state)), kReverse);
    __m128i e = _mm_insert_epi32(_mm_setzero_si128(), static_cast<int>(state[4]), 3);
    for (; count; --count, blocks += kBlock) {
        Lanes s;
        s.abcd = abcd;
        s.before = e;
        groups(s, blocks, std::make_index_sequence<20>{});
        abcd = _mm_add_epi32(abcd, s.abcd);
        e = _mm_sha1nexte_epu32(s.before, e);
    }
    _mm_storeu_si128(reinterpret_cast<__m128i*>(state), _mm_shuffle_epi32(abcd, kReverse));
    state[4] = static_cast<uint32_t>(_mm_extract_epi32(e, 3));
}

bool has_sha() {
    constexpr int kSsse3 = 1 << 9, kSse41 = 1 << 19, kSha = 1 << 29;
    int r[4];   // eax, ebx, ecx, edx
    __cpuid(r, 0);
    if (r[0] < 7) return false;
    __cpuid(r, 1);
    if (!(r[2] & kSsse3) || !(r[2] & kSse41)) return false;
    __cpuidex(r, 7, 0);
    return r[1] & kSha;
}

#else   // ARMv8

struct Lanes {
    uint32x4_t abcd;
    uint32_t e;
    uint32x4_t w[4];   // the last 16 message words
};

template <size_t G>
NX_SHA_INLINE void group(Lanes& s, const uint8_t* block) {
    uint32x4_t& w = s.w[G % 4];
    if constexpr (G < 4) w = vreinterpretq_u32_u8(vrev32q_u8(vld1q_u8(block + 16 * G)));
    else w = vsha1su1q_u32(vsha1su0q_u32(w, s.w[(G + 1) % 4], s.w[(G + 2) % 4]), s.w[(G + 3) % 4]);
    const uint32x4_t w_k = vaddq_u32(w, vdupq_n_u32(kRoundConstant[G / 5]));
    const uint32_t next_e = vsha1h_u32(vgetq_lane_u32(s.abcd, 0));
    if constexpr (G < 5) s.abcd = vsha1cq_u32(s.abcd, s.e, w_k);
    else if constexpr (G >= 10 && G < 15) s.abcd = vsha1mq_u32(s.abcd, s.e, w_k);
    else s.abcd = vsha1pq_u32(s.abcd, s.e, w_k);
    s.e = next_e;
}

template <size_t... G>
NX_SHA_INLINE void groups(Lanes& s, const uint8_t* block, std::index_sequence<G...>) {
    (group<G>(s, block), ...);
}

NX_SHA_TARGET void compress_hardware(uint32_t state[5], const uint8_t* blocks, size_t count) {
    uint32x4_t abcd = vld1q_u32(state);
    uint32_t e = state[4];
    for (; count; --count, blocks += kBlock) {
        Lanes s;
        s.abcd = abcd;
        s.e = e;
        groups(s, blocks, std::make_index_sequence<20>{});
        abcd = vaddq_u32(abcd, s.abcd);
        e += s.e;
    }
    vst1q_u32(state, abcd);
    state[4] = e;
}

bool has_sha() {
#if defined(__linux__)
    return getauxval(AT_HWCAP) & HWCAP_SHA1;
#else
    return true;   // every ARM Mac
#endif
}

#endif
#endif   // NX_SHA_TARGET

Compress pick_compress() {
#if defined(NX_SHA_TARGET)
    if (has_sha()) return compress_hardware;
#endif
    return compress_portable;
}

void compress(uint32_t state[5], const uint8_t* blocks, size_t count) {
    static const Compress chosen = pick_compress();
    chosen(state, blocks, count);
}

}  // namespace

void Sha1::update(const void* data, size_t size) {
    if (!size) return;   // `data` may be null then
    auto* p = static_cast<const uint8_t*>(data);
    const size_t waiting = size_ % kBlock;
    size_ += size;
    if (waiting) {
        const size_t n = std::min(size, kBlock - waiting);
        std::memcpy(block_ + waiting, p, n);
        if (waiting + n < kBlock) return;
        compress(state_, block_, 1);
        p += n;
        size -= n;
    }
    if (size >= kBlock) compress(state_, p, size / kBlock);
    std::memcpy(block_, p + size / kBlock * kBlock, size % kBlock);
}

void Sha1::finish(uint8_t digest[20]) {
    size_t used = size_ % kBlock;
    block_[used++] = 0x80;
    if (used > kLengthAt) {   // no room for the length: it goes into a block of its own
        std::memset(block_ + used, 0, kBlock - used);
        compress(state_, block_, 1);
        used = 0;
    }
    std::memset(block_ + used, 0, kLengthAt - used);
    const uint64_t bits = __builtin_bswap64(size_ * 8);
    std::memcpy(block_ + kLengthAt, &bits, sizeof bits);
    compress(state_, block_, 1);
    for (int i = 0; i < 5; ++i) {
        const uint32_t word = __builtin_bswap32(state_[i]);
        std::memcpy(digest + 4 * i, &word, sizeof word);
    }
}

}  // namespace nxrt::nvn::be
