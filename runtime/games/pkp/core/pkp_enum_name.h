// SPDX-License-Identifier: GPL-3.0-or-later
// Game layer: the name of an enumerator, for log lines (clang's __PRETTY_FUNCTION__ prints the value as "E::Name" for an enumerator and
// as "(E)5" for a number that has none). The names are string views into the binary, found at compile time for the values 0 .. N-1 (N
// is the template argument: it has to cover the enum's largest value). A value with no name gives an empty view.
#pragma once
#include <array>
#include <cstddef>
#include <string_view>
#include <utility>

namespace nxrt::games::pkp {

namespace enum_name_detail {

template <auto V>
constexpr std::string_view value_name() {
    constexpr std::string_view fn = __PRETTY_FUNCTION__;
    const size_t eq = fn.rfind("V = ");
    const size_t end = fn.rfind(']');
    if (eq == std::string_view::npos || end == std::string_view::npos || end < eq + 4) return {};
    std::string_view v = fn.substr(eq + 4, end - eq - 4);
    const size_t colons = v.rfind("::");
    if (colons != std::string_view::npos) v = v.substr(colons + 2);
    return v.find_first_of("()") == std::string_view::npos && !v.empty() && (v[0] < '0' || v[0] > '9') ? v : std::string_view{};
}

template <typename E, size_t... I>
constexpr std::array<std::string_view, sizeof...(I)> names(std::index_sequence<I...>) {
    return {{value_name<static_cast<E>(I)>()...}};
}

template <typename E, size_t N>
inline constexpr std::array<std::string_view, N> kNames = names<E>(std::make_index_sequence<N>{});

}  // namespace enum_name_detail

template <size_t N, typename E>
constexpr std::string_view enum_name(E value) {
    const size_t i = static_cast<size_t>(value);
    return i < N ? enum_name_detail::kNames<E, N>[i] : std::string_view{};
}

}  // namespace nxrt::games::pkp
