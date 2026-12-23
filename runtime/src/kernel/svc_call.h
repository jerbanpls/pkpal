// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
// Kernel calls as plain functions. A call is written with typed parameters and a typed answer; `entry` makes the register handler for it
// at compile time, and a constexpr table of entries is a group:
//
//   uint32_t map(uint64_t to, uint64_t from, uint64_t size);          // x0, x1, x2 -> result in w0
//   Answer<1> open(uint32_t name);                                    // x1 -> result in w0, x1
//   constexpr Entry kCalls[] = {entry<0x04, map>, entry<0x1F, open, 1>};
//   install(kCalls);
//
// Parameters take the registers in order from `First` on, cut to their type (a register a call does not use is an unnamed parameter).
// A first parameter ::Ctx* takes the registers as a whole and none of them. What the function returns:
//   uint32_t    the result, in w0; every other register stays
//   Answer<N>   the result and x1..xN; made from a result alone it leaves x1..xN as they are
//   Value       a 64-bit x0 that is no result code
//   void        nothing is written: calls without an answer, and handlers that work on the Ctx themselves
#pragma once
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <type_traits>
#include <utility>

#include "nxrt/abi.h"
#include "nxrt/log.h"
#include "nxrt/svc.h"

namespace nxrt::svc_call {

template <int N>
struct Answer {
    uint32_t result;
    bool has_values;
    uint64_t values[N] = {};
    Answer(uint32_t rc) : result(rc), has_values(false) {}
    template <class... V>
        requires(sizeof...(V) == N)
    Answer(uint32_t rc, V... v) : result(rc), has_values(true), values{static_cast<uint64_t>(v)...} {}
};
struct Value {
    uint64_t x0;
};

enum class Log { Nothing, Refusals };   // Refusals: a warning with the arguments and the caller for every result that is not 0

struct Entry {
    uint32_t number;
    SvcHandler handler;
};

namespace unpacking {

template <size_t N>
[[gnu::cold, gnu::noinline]] void log_refusal(uint32_t number, uint32_t result, const uint64_t (&args)[N], uint64_t caller) {
    std::string list;
    for (const uint64_t a : args) {
        char hex[24];
        std::snprintf(hex, sizeof hex, "%s%llx", list.empty() ? "" : ", ", static_cast<unsigned long long>(a));
        list += hex;
    }
    NXLOG_W("svc", "%s(%s) answered 0x%x, caller %llx", svc_name(number), list.c_str(), result, static_cast<unsigned long long>(caller));
}

inline uint32_t store(::Ctx* c, uint32_t result) {
    c->x[0] = result;
    return result;
}
template <int N>
uint32_t store(::Ctx* c, const Answer<N>& a) {
    c->x[0] = a.result;
    if (a.has_values)
        for (int i = 0; i < N; ++i) c->x[1 + i] = a.values[i];
    return a.result;
}
inline uint32_t store(::Ctx* c, Value v) {
    c->x[0] = v.x0;
    return 0;
}

// The handler of Fn. Shape splits the signature: R the answer, A the parameters read from registers.
template <class Signature>
struct Shape;
template <class R, class... A>
struct Shape<R (*)(A...)> {
    template <uint32_t Number, auto Fn, int First, Log Refused>
    static void handle(::Ctx* c) {
        unpack<Number, First, Refused>(c, [](::Ctx*, A... a) { return Fn(a...); }, std::index_sequence_for<A...>{});
    }

protected:
    template <uint32_t Number, int First, Log Refused, class Call, size_t... I>
    static void unpack(::Ctx* c, Call call, std::index_sequence<I...>) {
        static_assert(First + sizeof...(A) <= 8, "a kernel call has eight argument registers");
        static_assert((std::is_integral_v<A> && ...), "a register holds an integer");
        if constexpr (std::is_void_v<R>) {
            call(c, static_cast<A>(c->x[First + I])...);
        } else if constexpr (Refused == Log::Refusals) {
            const uint64_t args[] = {c->x[First + I]...};
            if (const uint32_t rc = store(c, call(c, static_cast<A>(c->x[First + I])...))) log_refusal(Number, rc, args, c->x[30]);
        } else {
            store(c, call(c, static_cast<A>(c->x[First + I])...));
        }
    }
};
template <class R, class... A>
struct Shape<R (*)(::Ctx*, A...)> : Shape<R (*)(A...)> {
    template <uint32_t Number, auto Fn, int First, Log Refused>
    static void handle(::Ctx* c) {
        Shape::template unpack<Number, First, Refused>(c, [](::Ctx* ctx, A... a) { return Fn(ctx, a...); }, std::index_sequence_for<A...>{});
    }
};

}  // namespace unpacking

template <uint32_t Number, auto Fn, int First = 0, Log Refused = Log::Nothing>
inline constexpr Entry entry{Number, &unpacking::Shape<decltype(Fn)>::template handle<Number, Fn, First, Refused>};

template <size_t N>
void install(const Entry (&calls)[N]) {
    for (const Entry& e : calls) svc_register(e.number, e.handler);
}

}  // namespace nxrt::svc_call
