// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
#include "relay_auth.h"

#include <algorithm>
#include <bit>
#include <cstring>

namespace nxrt::vnet {
namespace auth {
namespace {

constexpr uint32_t kRound[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01, 0x243185be,
    0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa,
    0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967, 0x27b70a85,
    0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3,
    0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070, 0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f,
    0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2,
};

constexpr std::string_view kSalt = "pkpal relay v4";

template <size_t N, class T>
std::array<uint8_t, N> le(T v) {
    std::array<uint8_t, N> b{};
    for (size_t i = 0; i < N; ++i) b[i] = static_cast<uint8_t>(uint64_t{v} >> (8 * i));
    return b;
}

Key16 first16(const Digest& d) {
    Key16 k;
    std::copy_n(d.begin(), k.size(), k.begin());
    return k;
}

// HKDF-Expand for one block of output: T(1) = HMAC(prk, info | 1).
Digest expand(const Digest& prk, std::initializer_list<Bytes> info) {
    static constexpr uint8_t kOne = 1;
    uint8_t all[64];
    size_t n = 0;
    for (const Bytes b : info) {
        std::memcpy(all + n, b.data(), b.size());
        n += b.size();
    }
    return Hmac(prk)({Bytes(all, n), Bytes(&kOne, 1)});
}

}  // namespace

void Sha256::block(const uint8_t* p) {
    uint32_t w[64];
    for (int i = 0; i < 16; ++i) w[i] = uint32_t{p[4 * i]} << 24 | uint32_t{p[4 * i + 1]} << 16 | uint32_t{p[4 * i + 2]} << 8 | p[4 * i + 3];
    for (int i = 16; i < 64; ++i) {
        const uint32_t a = w[i - 15], b = w[i - 2];
        w[i] = w[i - 16] + w[i - 7] + (std::rotr(a, 7) ^ std::rotr(a, 18) ^ (a >> 3)) + (std::rotr(b, 17) ^ std::rotr(b, 19) ^ (b >> 10));
    }
    std::array<uint32_t, 8> s = h_;
    auto& [a, b, c, d, e, f, g, h] = s;
    for (int i = 0; i < 64; ++i) {
        const uint32_t t1 = h + (std::rotr(e, 6) ^ std::rotr(e, 11) ^ std::rotr(e, 25)) + ((e & f) ^ (~e & g)) + kRound[i] + w[i];
        const uint32_t t2 = (std::rotr(a, 2) ^ std::rotr(a, 13) ^ std::rotr(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
        h = g, g = f, f = e, e = d + t1, d = c, c = b, b = a, a = t1 + t2;
    }
    for (size_t i = 0; i < 8; ++i) h_[i] += s[i];
}

void Sha256::update(Bytes d) {
    size_t fill = len_ % 64;
    len_ += d.size();
    if (fill) {
        const size_t k = std::min(64 - fill, d.size());
        std::memcpy(buf_.data() + fill, d.data(), k);
        d = d.subspan(k);
        if (fill + k < 64) return;
        block(buf_.data());
    }
    for (; d.size() >= 64; d = d.subspan(64)) block(d.data());
    if (!d.empty()) std::memcpy(buf_.data(), d.data(), d.size());
}

Digest Sha256::finish() {
    const uint64_t bits = len_ * 8;
    const size_t fill = len_ % 64;
    uint8_t pad[72] = {0x80};
    const size_t zeros = (fill < 56 ? 56 : 120) - fill;
    for (size_t i = 0; i < 8; ++i) pad[zeros + i] = static_cast<uint8_t>(bits >> (56 - 8 * i));
    update({pad, zeros + 8});
    Digest out;
    for (size_t i = 0; i < 32; ++i) out[i] = static_cast<uint8_t>(h_[i / 4] >> (24 - 8 * (i % 4)));
    return out;
}

Hmac::Hmac(Bytes key) {
    std::array<uint8_t, 64> k{};
    if (key.size() > k.size()) {
        Sha256 s;
        s.update(key);
        const Digest d = s.finish();
        std::copy(d.begin(), d.end(), k.begin());
    } else {
        std::copy(key.begin(), key.end(), k.begin());
    }
    for (uint8_t& b : k) b ^= 0x36;
    inner_.update(k);
    for (uint8_t& b : k) b ^= 0x36 ^ 0x5c;
    outer_.update(k);
}

Digest Hmac::operator()(std::initializer_list<Bytes> parts) const {
    Sha256 in = inner_, out = outer_;
    for (const Bytes p : parts) in.update(p);
    out.update(in.finish());
    return out.finish();
}

bool equal(const Key16& a, const Key16& b) {
    volatile uint8_t d = 0;
    for (size_t i = 0; i < a.size(); ++i) d = static_cast<uint8_t>(d | (a[i] ^ b[i]));
    return d == 0;
}

RoomKeys room_keys(const Key16& room_key) {
    RoomKeys k;
    k.prk = Hmac(bytes_of(kSalt))({room_key});
    k.room_id = first16(expand(k.prk, {bytes_of("room id")}));
    k.join_key = first16(expand(k.prk, {bytes_of("join key")}));
    return k;
}

Key16 join_proof(const Key16& join_key, const Key16& challenge, uint32_t client, uint32_t room) {
    return first16(Hmac(join_key)({bytes_of("join"), challenge, le<4>(client), le<4>(room)}));
}

Tagger::Tagger(const RoomKeys& k, const Key16& salt) : mac_(expand(k.prk, {bytes_of("datagram"), salt})) {}

Key16 Tagger::tag(uint64_t counter, const Route& r, Bytes payload) const {
    return first16(mac_({le<8>(counter), le<4>(r.src_ip), le<2>(r.src_port), le<4>(r.dst_ip), le<2>(r.dst_port), payload}));
}

bool ReplayWindow::accept(uint64_t c) {
    constexpr uint64_t kWords = kSpan / 64;
    if (c > top_) {
        // the words the window moves over are of counters not seen yet
        const uint64_t steps = std::min(c / 64 - top_ / 64, kWords);
        for (uint64_t i = 1; i <= steps; ++i) seen_[(top_ / 64 + i) % kWords] = 0;
        top_ = c;
    } else if (top_ / 64 - c / 64 >= kWords) {
        return false;
    }
    uint64_t& word = seen_[c / 64 % kWords];
    const uint64_t bit = uint64_t{1} << (c % 64);
    if (word & bit) return false;
    word |= bit;
    return true;
}

}  // namespace auth

std::array<uint8_t, 32> sha256(const void* p, size_t n) {
    auth::Sha256 s;
    s.update({static_cast<const uint8_t*>(p), n});
    return s.finish();
}

std::array<uint8_t, 16> passphrase_hash(const void* p, size_t n) { return auth::first16(sha256(p, n)); }

std::array<uint8_t, 8> mods_fingerprint(const std::string& name) {
    auth::Sha256 s;
    s.update(auth::bytes_of("pkpal mods v1"));
    s.update(auth::bytes_of(name));
    const auth::Digest d = s.finish();
    std::array<uint8_t, 8> f;
    std::copy_n(d.begin(), f.size(), f.begin());
    return f;
}

}  // namespace nxrt::vnet
