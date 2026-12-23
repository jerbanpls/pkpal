// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
// Integer SIMD on the compiler's vector types. A statement views its registers as host vectors, computes on all 128 bits and
// keeps the bytes the instruction writes. T is always the lane type; arithmetic that may wrap is done on unsigned lanes.
#pragma once

namespace nx {

template <typename T> using Full = T __attribute__((vector_size(16)));
template <typename T> using Half = T __attribute__((vector_size(8)));
template <typename T> using Unsigned = std::make_unsigned_t<T>;
template <typename T> using Signed = std::make_signed_t<T>;

template <typename T> struct Twice;
template <> struct Twice<int8_t> { using type = int16_t; };
template <> struct Twice<int16_t> { using type = int32_t; };
template <> struct Twice<int32_t> { using type = int64_t; };
template <> struct Twice<uint8_t> { using type = uint16_t; };
template <> struct Twice<uint16_t> { using type = uint32_t; };
template <> struct Twice<uint32_t> { using type = uint64_t; };
template <typename T> using Wide = typename Twice<T>::type;

template <typename T> inline constexpr int lane_bits = 8 * sizeof(T);
template <typename T> inline constexpr T lane_max = std::numeric_limits<T>::max();
template <typename T> inline constexpr T lane_min = std::numeric_limits<T>::min();

// ---- registers and host vectors

// All 16 bytes of a register or vector as lanes of T.
template <typename T, typename V>
NX_INLINE Full<T> as(const V& v) { return __builtin_bit_cast(Full<T>, v); }

template <typename T>
NX_INLINE Full<T> all(T x) { return Full<T>{} + x; }

// The lower (0) or upper (1) half of a register.
template <typename T, int Part>
NX_INLINE Half<T> half(const V128& v) {
    Full<uint64_t> d = as<uint64_t>(v);
    return __builtin_bit_cast(Half<T>, __builtin_shufflevector(d, d, Part));
}

// The same with every lane extended to twice its width.
template <typename T, int Part>
NX_INLINE Full<Wide<T>> wide(const V128& v) { return __builtin_convertvector((half<T, Part>(v)), Full<Wide<T>>); }

// The first Bytes bytes of a vector or number as a register, the rest zero.
template <int Bytes, typename V>
NX_INLINE V128 keep(const V& v) {
    V128 r{};
    memcpy(&r, &v, Bytes);
    return r;
}

template <typename T>
NX_INLINE V128 with_upper(const V128& old, Half<T> upper) {
    V128 r = old;
    memcpy(&r.u64[1], &upper, 8);
    return r;
}

// ---- per lane

// (a + b) / 2, (a + b + 1) / 2 and (a - b) / 2, rounded down, without the carry leaving the lane: what the operands share counts
// in full, what they differ in by half.
template <typename T>
NX_INLINE Full<Unsigned<T>> halving_add(Full<T> a, Full<T> b) {
    using U = Unsigned<T>;
    return as<U>(a & b) + as<U>((a ^ b) >> 1);
}
template <typename T>
NX_INLINE Full<Unsigned<T>> rounding_halving_add(Full<T> a, Full<T> b) {
    using U = Unsigned<T>;
    return as<U>(a | b) - as<U>((a ^ b) >> 1);
}
template <typename T>
NX_INLINE Full<Unsigned<T>> halving_sub(Full<T> a, Full<T> b) {
    using U = Unsigned<T>;
    return as<U>((a ^ b) >> 1) - as<U>(~a & b);
}

template <typename T>
NX_INLINE Full<Unsigned<T>> distance(Full<T> a, Full<T> b) {
    using U = Unsigned<T>;
    return as<U>(__builtin_elementwise_max(a, b)) - as<U>(__builtin_elementwise_min(a, b));
}

// a + b, saturated to a's range, where only one of the two is signed. Turning the top bit of a moves its range onto that of b's
// type, sums included.
template <typename A, typename B>
NX_INLINE Full<B> add_other_sign(Full<A> a, Full<B> b) {
    Full<B> top = all(B(B(1) << (lane_bits<B> - 1)));
    return __builtin_elementwise_add_sat(as<B>(a) ^ top, b) ^ top;
}

// The high half of the doubled product. Only the square of the lowest value does not fit: it arrives as the lowest value, which
// no other pair gives, and becomes the highest.
template <bool Round, typename T>
NX_INLINE Full<T> doubling_high(Full<T> a, Full<T> b) {
    constexpr Wide<T> rounding = Round ? Wide<T>(1) << (lane_bits<T> - 2) : 0;
    Full<T> r;
#if defined(__SSE2__) && !defined(__SSE4_1__)
    // Plain x86-64 multiplies 32-bit lanes only unsigned, even and odd ones apart. A negative factor then counts 2^32 too much, so
    // the other factor comes off the upper word. Two multiplications this way, six when the compiler does it.
    if constexpr (sizeof(T) == 4) {
        constexpr uint64_t lower = 0xffffffffull;
        Full<uint64_t> x = as<uint64_t>(a), y = as<uint64_t>(b);
        Full<uint64_t> excess = as<uint64_t>(as<uint32_t>((a >> 31) & b) + as<uint32_t>((b >> 31) & a));
        Full<uint64_t> even = (x & lower) * (y & lower) - (excess << 32) + uint64_t(rounding);
        Full<uint64_t> odd = (x >> 32) * (y >> 32) - (excess & ~lower) + uint64_t(rounding);
        r = as<T>((even >> 31 & lower) | (odd << 1 & ~lower));
    } else
#endif
    {
        using Product = Wide<T> __attribute__((vector_size(32)));
        Product p = __builtin_convertvector(a, Product) * __builtin_convertvector(b, Product) + rounding;
        r = __builtin_convertvector(p >> (lane_bits<T> - 1), Full<T>);
    }
    return r ^ as<T>(r == lane_min<T>);
}

// The doubled product of lanes already extended to T, with the same single exception.
template <typename T>
NX_INLINE Full<T> doubled_product(Full<T> a, Full<T> b) {
    Full<T> r = as<T>(as<Unsigned<T>>(a * b) << 1);
    return r ^ as<T>(r == lane_min<T>);
}

// Carry-less product of bytes extended to 16 bits.
NX_INLINE Full<uint16_t> carryless_bytes(Full<uint16_t> a, Full<uint16_t> b) {
    Full<uint16_t> r{};
#pragma clang loop unroll(full)
    for (int n = 0; n < 8; n++) r ^= a * (b & uint16_t(1 << n));
    return r;
}

// ---- pairs

template <typename, int...> struct Order {};
constexpr int pair_lane(int k, int lanes, int used) { return k < used ? k : k < 2 * used ? lanes + k - used : -1; }

template <int Bytes, int Odd, typename T, int... K>
NX_INLINE Full<T> pick(Full<T> a, Full<T> b, Order<int, K...>) {
    return __builtin_shufflevector(a, b, pair_lane(2 * K + Odd, sizeof...(K), Bytes / sizeof(T))...);
}
// The even (Odd = 0) or odd lanes of the first Bytes bytes of a, then those of b.
template <int Bytes, int Odd, typename T>
NX_INLINE Full<T> every_other(Full<T> a, Full<T> b) {
    return pick<Bytes, Odd, T>(a, b, __make_integer_seq<Order, int, 16 / sizeof(T)>{});
}

// Each pair of neighbours added in twice the width.
template <typename T>
NX_INLINE Full<Unsigned<Wide<T>>> pair_sum(Full<T> v) {
    using W = Wide<T>;
    using U = Unsigned<W>;
    Full<W> even = as<W>(as<U>(v) << lane_bits<T>) >> lane_bits<T>;
    return as<U>(even) + as<U>(as<W>(v) >> lane_bits<T>);
}

// ---- shifts by a constant; to the right N may be the whole lane width

template <int N, typename T>
NX_INLINE Full<Unsigned<T>> shift_right(Full<T> v) {
    if constexpr (N < lane_bits<T>) return as<Unsigned<T>>(v >> N);
    else if constexpr (std::is_signed_v<T>) return as<Unsigned<T>>(v >> (lane_bits<T> - 1));
    else return Full<T>{};
}
// Adding the last bit shifted out rounds without a carry out of the lane.
template <int N, typename T>
NX_INLINE Full<Unsigned<T>> rounding_shift_right(Full<T> v) {
    return shift_right<N>(v) + as<Unsigned<T>>((v >> (N - 1)) & T(1));
}

// The bits of `old` that v does not shift into stay.
template <int N, typename T>
NX_INLINE Full<T> insert_left(Full<T> old, Full<T> v) { return (old & ~(~Full<T>{} << N)) | (v << N); }
template <int N, typename T>
NX_INLINE Full<T> insert_right(Full<T> old, Full<T> v) { return (old & ~shift_right<N>(~Full<T>{})) | shift_right<N>(v); }

template <typename T, typename W>
NX_INLINE Half<T> narrow(Full<W> v) { return __builtin_convertvector(v, Half<T>); }

// The nearest value T can hold. T and W may differ in sign (signed in, unsigned out).
template <typename T, typename W>
NX_INLINE Half<T> saturate(Full<W> v) {
    v = __builtin_elementwise_min(v, all(W(lane_max<T>)));
    if constexpr (std::is_signed_v<W>) v = __builtin_elementwise_max(v, all(W(lane_min<T>)));
    return narrow<T>(v);
}

// ---- shifts by a register: the lowest byte of each count lane, signed; negative counts go to the right

template <typename T>
NX_INLINE Full<Signed<T>> shift_counts(const V128& v) {
    constexpr int unused = lane_bits<T> - 8;
    return as<Signed<T>>(as<Unsigned<T>>(v) << unused) >> unused;
}

// v << count for counts from 0 on. At or beyond the lane width nothing of v is left, which saturates unless v is zero.
template <bool Saturate, typename T>
NX_INLINE Full<T> shift_left(Full<T> v, Full<Signed<T>> count) {
    constexpr int top = lane_bits<T> - 1;
    using U = Unsigned<T>;
    Full<T> by = as<T>(count & Signed<T>(top));
    Full<T> r = as<T>(as<U>(v) << as<U>(by)) & as<T>(count <= Signed<T>(top));
    if constexpr (!Saturate) return r;
    Full<T> limit = all(lane_max<T>);
    if constexpr (std::is_signed_v<T>) limit ^= v >> top;
    return (r >> by) == v ? r : limit;
}

template <bool Round, bool Saturate, typename T>
NX_INLINE Full<T> shift_by(Full<T> v, Full<Signed<T>> count) {
    constexpr int top = lane_bits<T> - 1;
    using U = Unsigned<T>;
    // To the right in two steps, by n - 1 (= ~count) and by 1: neither reaches the lane width, and the rounding bit is at hand.
    Full<U> before = as<U>(~count);
    Full<T> last = v >> as<T>(__builtin_elementwise_min(before, all(U(top))));
    Full<T> right = last >> 1;
    if constexpr (Round) {
        right += last & T(1);
        // beyond the width not even the rounding bit is left (a signed lane has come to zero by itself)
        if constexpr (!std::is_signed_v<T>) right &= as<T>(before <= U(top));
    }
    return count < 0 ? right : shift_left<Saturate>(v, count);
}

}  // namespace nx
