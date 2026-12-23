// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
// A service's commands as a constexpr table. A row is one of:
//   call<fn>(id, name)              a plain function: its parameters are read from the request, what it returns is the reply
//   fixed(id, name, value)          always the same number
//   accepted(id, name)              taken, nothing done
//   refused(id, name, code)         always this error
//   kept<state, &State::member>(get id, name, set id, name)   one stored std::atomic, read by one command and set by the other
// add_rows<table>(service) registers them; the table is known to the compiler, so a row costs what a handler written by hand costs.
//
// Parameters of a function: InBuf<n> and OutBuf are buffers, every other type is the next value of the raw arguments, at its own alignment.
// Results: void, a Code, a value, an Answer (a value or an error), a Handle (copied to the game) or a service object.
#pragma once
#include <array>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <type_traits>
#include <utility>

#include "nxrt/ipc.h"
#include "nxrt/log.h"

namespace nxrt::services::typed {

template <size_t n>
struct InBuf : ipc::GuestBuffer {};
struct OutBuf : ipc::GuestBuffer {};

struct Code {
    uint32_t value = 0;
};
struct Handle {
    uint32_t value = 0;
};
template <typename T>
struct Answer {
    Answer(T v) : value(std::move(v)) {}
    Answer(Code c) : error(c) {}
    Code error;
    T value{};
};

struct Row {
    using Run = uint32_t(const Row&, ipc::Incoming&, ipc::Outgoing&);
    uint32_t id;
    const char* name;
    Run* run;
    uint64_t value = 0;       // fixed: the number, refused: the code
    uint8_t size = 0;         // fixed: its bytes
    uint32_t set_id = 0;      // kept: the second command
    const char* set_name = nullptr;
    Run* set = nullptr;
};

namespace detail {

template <typename T>
struct Param {
    static constexpr size_t kSize = sizeof(T), kAlign = alignof(T);
    static T read(const ipc::Incoming& req, size_t at) {
        if constexpr (std::same_as<T, bool>) return req.read<uint8_t>(at) != 0;
        else return req.read<T>(at);
    }
};
template <size_t n>
struct Param<InBuf<n>> {
    static constexpr size_t kSize = 0, kAlign = 1;
    static InBuf<n> read(const ipc::Incoming& req, size_t) { return {req.input(n)}; }
};
template <>
struct Param<OutBuf> {
    static constexpr size_t kSize = 0, kAlign = 1;
    static OutBuf read(const ipc::Incoming& req, size_t) { return {req.output(0)}; }
};

// Where each parameter lies in the raw arguments.
template <typename... P>
consteval auto offsets() {
    std::array<size_t, sizeof...(P)> at{};
    [[maybe_unused]] size_t i = 0, end = 0;
    ((end = (end + Param<P>::kAlign - 1) / Param<P>::kAlign * Param<P>::kAlign, at[i++] = end, end += Param<P>::kSize), ...);
    return at;
}

inline uint32_t reply(ipc::Outgoing&, Code c) { return c.value; }
inline uint32_t reply(ipc::Outgoing& rsp, Handle h) {
    rsp.copied.push_back(h.value);
    return 0;
}
inline uint32_t reply(ipc::Outgoing& rsp, std::shared_ptr<ipc::Service> object) {
    rsp.put_service(std::move(object));
    return 0;
}
template <typename T>
    requires std::is_trivially_copyable_v<T>
uint32_t reply(ipc::Outgoing& rsp, const T& value) {
    rsp.put(value);
    return 0;
}
template <typename T>
uint32_t reply(ipc::Outgoing& rsp, Answer<T> a) {
    return a.error.value ? a.error.value : reply(rsp, std::move(a.value));
}

template <typename R, typename... P>
uint32_t invoke(R (*fn)(P...), const ipc::Incoming& req, ipc::Outgoing& rsp) {
    return [&]<size_t... i>(std::index_sequence<i...>) -> uint32_t {
        [[maybe_unused]] constexpr auto at = offsets<P...>();
        if constexpr (std::is_void_v<R>) {
            fn(Param<P>::read(req, at[i])...);
            return 0;
        } else {
            return reply(rsp, fn(Param<P>::read(req, at[i])...));
        }
    }(std::index_sequence_for<P...>{});
}

}  // namespace detail

template <auto fn>
constexpr Row call(uint32_t id, const char* name) {
    return {id, name, [](const Row&, ipc::Incoming& req, ipc::Outgoing& rsp) { return detail::invoke(fn, req, rsp); }};
}

constexpr Row fixed(uint32_t id, const char* name, std::integral auto value) {
    return {.id = id,
            .name = name,
            .run = [](const Row& row, ipc::Incoming&, ipc::Outgoing& rsp) -> uint32_t {
                const auto* bytes = reinterpret_cast<const uint8_t*>(&row.value);   // little endian, as the console
                rsp.bytes.insert(rsp.bytes.end(), bytes, bytes + row.size);
                return 0;
            },
            .value = static_cast<uint64_t>(value),
            .size = sizeof value};
}

constexpr Row accepted(uint32_t id, const char* name) {
    return {id, name, [](const Row& row, ipc::Incoming&, ipc::Outgoing&) -> uint32_t {
                NXLOG_D("services", "%s: accepted, nothing done", row.name);
                return 0;
            }};
}

constexpr Row refused(uint32_t id, const char* name, uint32_t code) {
    return {.id = id,
            .name = name,
            .run = [](const Row& row, ipc::Incoming&, ipc::Outgoing&) -> uint32_t {
                const uint32_t answer = static_cast<uint32_t>(row.value);
                NXLOG_W("services", "%s: not offered here, answering 0x%x", row.name, answer);
                return answer;
            },
            .value = code};
}

template <auto state, auto member>
constexpr Row kept(uint32_t get_id, const char* get_name, uint32_t set_id, const char* set_name) {
    return {.id = get_id,
            .name = get_name,
            .run = [](const Row&, ipc::Incoming&, ipc::Outgoing& rsp) { return detail::reply(rsp, (state().*member).load()); },
            .set_id = set_id,
            .set_name = set_name,
            .set = [](const Row&, ipc::Incoming& req, ipc::Outgoing&) -> uint32_t {
                state().*member = detail::Param<decltype((state().*member).load())>::read(req, 0);
                return 0;
            }};
}

template <const auto& rows>
void add_rows(ipc::Service& s) {
    const auto add = [&s]<size_t i>() {
        s.on(rows[i].id, rows[i].name, [](ipc::Incoming& req, ipc::Outgoing& rsp) { return rows[i].run(rows[i], req, rsp); });
        if constexpr (rows[i].set != nullptr)
            s.on(rows[i].set_id, rows[i].set_name, [](ipc::Incoming& req, ipc::Outgoing& rsp) { return rows[i].set(rows[i], req, rsp); });
    };
    [&]<size_t... i>(std::index_sequence<i...>) {
        (add.template operator()<i>(), ...);
    }(std::make_index_sequence<std::extent_v<std::remove_reference_t<decltype(rows)>>>{});
}

}  // namespace nxrt::services::typed
