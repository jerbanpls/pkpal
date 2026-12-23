// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
// Room codes (lobby.h): 80 random bits in Douglas Crockford's Base 32, and the room's secret made from them.
#include "lobby.h"

#include <algorithm>
#include <string_view>

#include "secure_random.h"

namespace nxrt::vnet {
namespace {

constexpr std::string_view kSymbols = "0123456789ABCDEFGHJKMNPQRSTVWXYZ";

// The symbol a typed character stands for; 0 when it stands for none.
char symbol(char c) {
    if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
    if (c == 'O') return '0';
    if (c == 'I' || c == 'L') return '1';
    return kSymbols.find(c) != std::string_view::npos ? c : '\0';
}

}  // namespace

bool room_code_normalize(const std::string& in, std::string* out) {
    std::string code;
    for (const char c : in) {
        if (c == '-' || c == ' ') continue;
        const char s = symbol(c);
        if (!s || code.size() == kRoomCodeLen) return false;
        code += s;
    }
    if (code.size() != kRoomCodeLen) return false;
    if (out) *out = std::move(code);
    return true;
}

std::string room_code_format(const std::string& norm) {
    std::string s;
    for (size_t i = 0; i < norm.size(); ++i) {
        if (i && i % 4 == 0) s += '-';
        s += norm[i];
    }
    return s;
}

std::string room_code_new() {
    uint8_t random[kRoomCodeLen * 5 / 8];
    if (!secure_random(random, sizeof random)) return {};
    std::string code;
    uint32_t bits = 0;
    int have = 0;
    for (const uint8_t b : random) {
        bits = bits << 8 | b;
        for (have += 8; have >= 5; have -= 5) code += kSymbols[bits >> (have - 5) & 31];
    }
    std::fill_n(static_cast<volatile uint8_t*>(random), sizeof random, uint8_t{0});   // volatile: not optimised away
    return code;
}

Key16 room_key(const std::string& norm) {
    const std::string text = "pokopia-relay room v1" + norm;
    const auto d = sha256(text.data(), text.size());
    Key16 k;
    std::copy_n(d.begin(), k.size(), k.begin());
    return k;
}

}  // namespace nxrt::vnet
