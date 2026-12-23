// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
// What a room code proves on a relay (RELAY_PROTOCOL.md "Room codes"): SHA-256 (FIPS 180-4), HMAC (RFC 2104) and HKDF (RFC 5869), the keys of a
// room, the proof a JOIN carries and the tag behind every game datagram. The relay gets the room id and the join key, never the room key
// or the datagram key: it can match and refuse players, it cannot make a datagram the players accept. Nothing is encrypted.
#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <span>
#include <string_view>

#include "lobby.h"

namespace nxrt::vnet::auth {

using Digest = std::array<uint8_t, 32>;
using Bytes = std::span<const uint8_t>;

inline Bytes bytes_of(std::string_view s) { return {reinterpret_cast<const uint8_t*>(s.data()), s.size()}; }

class Sha256 {
public:
    void update(Bytes d);
    Digest finish();   // once; the object is used up

private:
    void block(const uint8_t* p);
    std::array<uint32_t, 8> h_{0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    std::array<uint8_t, 64> buf_{};
    uint64_t len_ = 0;
};

// HMAC-SHA256 with its key already absorbed: a datagram's tag costs no key set-up.
class Hmac {
public:
    explicit Hmac(Bytes key);
    Digest operator()(std::initializer_list<Bytes> parts) const;

private:
    Sha256 inner_, outer_;
};

bool equal(const Key16& a, const Key16& b);   // takes the same time wherever they differ

struct RoomKeys {
    Key16 room_id{};    // goes to the relay in HELLO: it lists the rooms with this id
    Key16 join_key{};   // goes to the relay in CREATE: it checks the visitors' proofs with it
    Digest prk{};       // stays with the players
};
RoomKeys room_keys(const Key16& room_key);
// What JOIN carries for a room with a code. `challenge` and `client` are this connection's (WELCOME), so a recorded proof is worth nothing.
Key16 join_proof(const Key16& join_key, const Key16& challenge, uint32_t client, uint32_t room);

// ---- game datagrams of a room with a code ----------------------------------------------------------------------------------------------
struct Route {
    uint32_t src_ip = 0;
    uint16_t src_port = 0;
    uint32_t dst_ip = 0;
    uint16_t dst_port = 0;
};

// The tagger of one room: its key comes from the room's keys and the salt JOINED gave, so nothing recorded in another room is accepted.
class Tagger {
public:
    Tagger(const RoomKeys& k, const Key16& salt);
    Key16 tag(uint64_t counter, const Route& r, Bytes payload) const;

private:
    Hmac mac_;
};

// The counters of one sender: each is accepted once, and none far behind the newest (960 are always kept; UDP reorders, and datagrams change
// between TCP and UDP). A counter is the sender's seat << 32 | n, so a member who comes back starts above everything it sent before.
class ReplayWindow {
public:
    static constexpr uint64_t kSpan = 1024;
    bool accept(uint64_t counter);

private:
    uint64_t top_ = 0;
    std::array<uint64_t, kSpan / 64> seen_{};
};

}  // namespace nxrt::vnet::auth
