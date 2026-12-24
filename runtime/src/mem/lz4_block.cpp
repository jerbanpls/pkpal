// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKP2NX contributors
// Copyright (C) 2026 PKPal contributors
// LZ4 raw blocks (lz4_block.h).
//
// The layout, from the public format description: a block is a run of sequences. Each starts with a token byte: the high nibble is the
// literal count, the low nibble the match length minus 4. A nibble of 15 continues in the following bytes, each added on, until a byte
// below 255. Then come the literals, then a 2-byte little-endian back offset and the match length bytes. The last sequence has literals only.
#include "lz4_block.h"

namespace nxrt::mem::lz4 {

/* ---- small helpers ---- */

static inline uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static inline void copy_fwd(uint8_t *d, const uint8_t *s, size_t n)
{
    /* Forward byte copy; the compiler widens it where the ranges allow. */
    while (n >= 8) {
        uint64_t w;
        __builtin_memcpy(&w, s, 8);
        __builtin_memcpy(d, &w, 8);
        d += 8;
        s += 8;
        n -= 8;
    }
    while (n--) *d++ = *s++;
}

/* ---- LZ4 decode ---- */

/* Reads a length continuation (bytes of 255 add on; the first byte below 255
   ends it) onto *len. False when the input ends first. */
static bool read_more(const uint8_t *src, size_t srclen, size_t *ip, size_t *len)
{
    for (;;) {
        if (*ip >= srclen) return false;
        uint8_t b = src[(*ip)++];
        *len += b;
        if (b != 255) return true;
    }
}

/* 16 bytes at once. Callers make sure both ends have the room. */
static inline void copy16(uint8_t *d, const uint8_t *s)
{
    uint64_t a, b;
    __builtin_memcpy(&a, s, 8);
    __builtin_memcpy(&b, s + 8, 8);
    __builtin_memcpy(d, &a, 8);
    __builtin_memcpy(d + 8, &b, 8);
}

/* Copies a match of len bytes from off bytes back. The output has room for
   len bytes; spare says how many more bytes after them may be written over
   (they are written again later or lie past the result). */
static inline void copy_match(uint8_t *d, size_t off, size_t len, size_t spare)
{
    const uint8_t *s = d - off;
    if (off >= 16 && spare >= 16) {
        /* Each 16-byte read ends before the bytes it writes begin. */
        for (size_t k = 0; k < len; k += 16) copy16(d + k, s + k);
        return;
    }
    if (off >= 8) {
        copy_fwd(d, s, len);
        return;
    }
    /* A short repeat: lay down the first copies byte by byte until the
       pattern is at least 8 bytes long, then copy from a whole number of
       periods back, which is far enough for 8-byte steps. */
    size_t step = off * ((8 + off - 1) / off);
    size_t first = step < len ? step : len;
    for (size_t i = 0; i < first; i++) d[i] = s[i];
    if (len > first) copy_fwd(d + first, d + first - step, len - first);
}

long unpack(const uint8_t *src, size_t srclen, uint8_t *dst, size_t dstcap)
{
    size_t ip = 0, op = 0;

    while (ip < srclen) {
        uint8_t token = src[ip++];

        size_t lit = token >> 4;
        if (lit == 15 && !read_more(src, srclen, &ip, &lit)) return -1;
        if (lit > srclen - ip || lit > dstcap - op) return -1;
        if (lit <= 16 && srclen - ip >= 16 && dstcap - op >= 16) {
            copy16(dst + op, src + ip); /* short literal run: one wide copy */
        } else {
            copy_fwd(dst + op, src + ip, lit);
        }
        ip += lit;
        op += lit;

        if (ip == srclen) break; /* the last sequence: literals only */

        if (srclen - ip < 2) return -1;
        size_t off = (size_t)src[ip] | (size_t)src[ip + 1] << 8;
        ip += 2;
        if (off == 0 || off > op) return -1;

        size_t len = token & 15;
        if (len == 15 && !read_more(src, srclen, &ip, &len)) return -1;
        len += 4;
        if (len > dstcap - op) return -1;

        size_t spare = dstcap - op - len;
        size_t room = (len + 15) & ~(size_t)15;
        copy_match(dst + op, off, len, spare >= room - len ? 16 : 0);
        op += len;
    }
    return (long)op;
}

/* ---- LZ4 encode ---- */

constexpr size_t MIN_MATCH = 4;  
constexpr size_t END_LITERALS = 5;  /* the last 5 bytes are always literals */
constexpr size_t MATCH_LIMIT = 12;  /* no match may start in the last 12 bytes */

static inline uint32_t hash4(uint32_t v)
{
    return (v * 2654435761u) >> 20;
}

/* Bytes needed to write a length of n beyond a full nibble (n >= 15). */
static inline size_t more_bytes(size_t n)
{
    return n >= 15 ? (n - 15) / 255 + 1 : 0;
}

static inline size_t put_more(uint8_t *o, size_t n)
{
    size_t k = 0;
    n -= 15;
    while (n >= 255) {
        o[k++] = 255;
        n -= 255;
    }
    o[k++] = (uint8_t)n;
    return k;
}

/* Writes one sequence: lit literals from s, then (when mlen) a match of mlen
   bytes at back offset off. Returns the new output size, or 0 if it does not
   fit in cap. */
static size_t put_seq(uint8_t *dst, size_t out, size_t cap, const uint8_t *s, size_t lit,
                      size_t off, size_t mlen)
{
    size_t need = 1 + more_bytes(lit) + lit;
    if (mlen) need += 2 + more_bytes(mlen - MIN_MATCH);
    if (need > cap - out) return 0;

    uint8_t *tok = dst + out++;
    uint8_t t = (uint8_t)((lit < 15 ? lit : 15) << 4);
    if (lit >= 15) out += put_more(dst + out, lit);
    copy_fwd(dst + out, s, lit);
    out += lit;
    if (mlen) {
        size_t m = mlen - MIN_MATCH;
        t |= (uint8_t)(m < 15 ? m : 15);
        dst[out++] = (uint8_t)off;
        dst[out++] = (uint8_t)(off >> 8);
        if (m >= 15) out += put_more(dst + out, m);
    }
    *tok = t;
    return out;
}

size_t pack(const uint8_t *src, size_t n, uint8_t *dst, size_t cap, uint16_t (&tab)[kTable])
{
    if (n > kMaxIn || cap == 0) return 0;

    size_t out = 0, anchor = 0;

    if (n > MATCH_LIMIT) {
        for (size_t i = 0; i < kTable; i++) tab[i] = 0;

        size_t last_start = n - MATCH_LIMIT; /* a match may start at or before this */
        size_t i = 1;                        /* position 0 is the table's empty value */
        while (i <= last_start) {
            uint32_t v = rd32(src + i);
            uint32_t h = hash4(v);
            size_t cand = tab[h];
            tab[h] = (uint16_t)i;

            if (cand < i && rd32(src + cand) == v) {
                /* Extend forward up to the end-literals limit, then back over
                   literals still pending. */
                size_t len = MIN_MATCH, stop = n - END_LITERALS;
                while (i + len + 8 <= stop) {
                    uint64_t x, y;
                    __builtin_memcpy(&x, src + cand + len, 8);
                    __builtin_memcpy(&y, src + i + len, 8);
                    if (x != y) break;
                    len += 8;
                }
                while (i + len < stop && src[cand + len] == src[i + len]) len++;
                while (i > anchor && cand > 0 && src[i - 1] == src[cand - 1]) {
                    i--;
                    cand--;
                    len++;
                }
                out = put_seq(dst, out, cap, src + anchor, i - anchor, i - cand, len);
                if (!out) return 0;
                i += len;
                anchor = i;
                /* Remember a position inside the match for the next search. */
                if (i - 2 <= last_start) tab[hash4(rd32(src + i - 2))] = (uint16_t)(i - 2);
                continue;
            }
            /* Step faster through data that keeps failing to match. */
            i += 1 + ((i - anchor) >> 6);
        }
    }

    out = put_seq(dst, out, cap, src + anchor, n - anchor, 0, 0);
    return out;
}

}  // namespace nxrt::mem::lz4
