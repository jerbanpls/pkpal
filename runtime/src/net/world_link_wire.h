// SPDX-License-Identifier: GPL-3.0-or-later
// The world link's datagram layout (design: nxrt/world_link.h). Internal to net/world_link*.cpp. Little-endian.
//   Header (16)  magic "NXWL" (4), version (1), kind (1), zero (2), the connection's token (8, chosen by the client).
//   CONNECT      u16 n + n hello bytes                        client -> server, resent every 250 ms until answered
//   ACCEPT       u16 n + n welcome bytes                      server -> client, again for each CONNECT of an open connection
//   REFUSE       u16 code, u16 n + n bytes of UTF-8 text      server -> client
//   BYE          u16 code, u16 n + n bytes of UTF-8 text      either way: the connection is over
//   DATA         seq u32, ack u32, sack u64, flags u8 (bit 0: first fragment of a message), first: total size u32; fragment bytes
//                seq counts from 1; ack = the next seq the sender expects (all below arrived); sack bit i: ack + 1 + i arrived early
//   ACK          ack u32, sack u64
//   UNREL        seq u32 + payload
//   PING / PONG  id u32, the pinger's clock in microseconds u64 (PONG echoes both)
#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "nxrt/world_link.h"

namespace nxrt::world_link::wire {

constexpr uint8_t kMagic[4] = {'N', 'X', 'W', 'L'};
constexpr uint8_t kVersion = 1;
enum Kind : uint8_t { kConnect = 1, kAccept = 2, kRefuse = 3, kBye = 4, kData = 5, kAck = 6, kUnrel = 7, kPing = 8, kPong = 9 };
const char* kind_name(uint8_t k);

// Optional UDP relay control packets ("NXWR", version 1; T1-TRANSPORT.md 2.2, launcher/world-relay).
constexpr uint8_t kRelayMagic[4] = {'N', 'X', 'W', 'R'};
constexpr uint8_t kRelayVersion = 1;
enum RelayKind : uint8_t { kRelayRegister = 1, kRelayRegistered = 2, kRelayRoute = 3 };
enum RelayStatus : uint8_t { kRelayOk = 0, kRelayIdInUse = 1, kRelayLimitReached = 2, kRelayBadId = 3 };

constexpr size_t kHeader = 16;
constexpr size_t kAckBlock = 12;                     // ack u32 + sack u64
constexpr size_t kDataHead = 4 + kAckBlock + 1;      // seq, ack block, flags
constexpr size_t kFirstHead = 4;                     // total size
constexpr uint8_t kFlagFirst = 0x01;
constexpr size_t kFragmentMax = kMaxPacket - kHeader - kDataHead - kFirstHead;   // every fragment, so a first one fits too
constexpr uint32_t kWindow = 64;                     // frames in flight (sender) and kept early (receiver): the sack map's width
static_assert(kMaxUnreliable + kHeader + 4 <= kMaxPacket, "an unreliable payload fits one datagram");
static_assert(kMaxHandshake + kHeader + 2 <= kMaxPacket, "a hello fits one datagram");

inline void put16(uint8_t* p, uint16_t v) {
    p[0] = static_cast<uint8_t>(v);
    p[1] = static_cast<uint8_t>(v >> 8);
}
inline void put32(uint8_t* p, uint32_t v) {
    for (int i = 0; i < 4; ++i) p[i] = static_cast<uint8_t>(v >> (8 * i));
}
inline void put64(uint8_t* p, uint64_t v) {
    for (int i = 0; i < 8; ++i) p[i] = static_cast<uint8_t>(v >> (8 * i));
}
inline uint16_t get16(const uint8_t* p) { return static_cast<uint16_t>(p[0] | (p[1] << 8)); }
inline uint32_t get32(const uint8_t* p) {
    return uint32_t{p[0]} | (uint32_t{p[1]} << 8) | (uint32_t{p[2]} << 16) | (uint32_t{p[3]} << 24);
}
inline uint64_t get64(const uint8_t* p) { return uint64_t{get32(p)} | (uint64_t{get32(p + 4)} << 32); }

inline void put_header(uint8_t* p, uint8_t kind, uint64_t token) {
    for (int i = 0; i < 4; ++i) p[i] = kMagic[i];
    p[4] = kVersion;
    p[5] = kind;
    put16(p + 6, 0);
    put64(p + 8, token);
}

struct Header {
    uint8_t kind = 0;
    uint64_t token = 0;
};
// False when p is not a world link datagram of this version (*why says what is wrong).
inline bool get_header(const uint8_t* p, size_t n, Header* h, const char** why) {
    if (n < kHeader) { *why = "shorter than a header"; return false; }
    for (int i = 0; i < 4; ++i)
        if (p[i] != kMagic[i]) { *why = "not a world link packet"; return false; }
    if (p[4] != kVersion) { *why = "another world link version"; return false; }
    if (p[5] < kConnect || p[5] > kPong) { *why = "unknown kind"; return false; }
    h->kind = p[5];
    h->token = get64(p + 8);
    if (!h->token) { *why = "zero token"; return false; }
    return true;
}

// A packet: header, then the body the builder appends.
inline std::vector<uint8_t> packet(uint8_t kind, uint64_t token, size_t body_reserve = 0) {
    std::vector<uint8_t> b(kHeader);
    b.reserve(kHeader + body_reserve);
    put_header(b.data(), kind, token);
    return b;
}
inline void append16(std::vector<uint8_t>& b, uint16_t v) {
    b.push_back(static_cast<uint8_t>(v));
    b.push_back(static_cast<uint8_t>(v >> 8));
}
// CONNECT / ACCEPT: bytes; REFUSE / BYE: code + text (cut to fit one datagram).
inline std::vector<uint8_t> blob_packet(uint8_t kind, uint64_t token, const std::vector<uint8_t>& bytes) {
    std::vector<uint8_t> b = packet(kind, token, 2 + bytes.size());
    append16(b, static_cast<uint16_t>(bytes.size()));
    b.insert(b.end(), bytes.begin(), bytes.end());
    return b;
}
inline std::vector<uint8_t> reason_packet(uint8_t kind, uint64_t token, uint16_t code, const std::string& text) {
    const size_t n = text.size() < 512 ? text.size() : 512;
    std::vector<uint8_t> b = packet(kind, token, 4 + n);
    append16(b, code);
    append16(b, static_cast<uint16_t>(n));
    b.insert(b.end(), text.begin(), text.begin() + static_cast<std::ptrdiff_t>(n));
    return b;
}
// Body readers: false when the body is short or has trailing bytes.
inline bool read_blob(const uint8_t* body, size_t n, std::vector<uint8_t>* out) {
    if (n < 2 || n != 2u + get16(body)) return false;
    out->assign(body + 2, body + n);
    return true;
}
inline bool read_reason(const uint8_t* body, size_t n, uint16_t* code, std::string* text) {
    if (n < 4 || n != 4u + get16(body + 2)) return false;
    *code = get16(body);
    text->assign(reinterpret_cast<const char*>(body + 4), n - 4);
    return true;
}

inline std::vector<uint8_t> relay_register_packet(const std::string& id, const uint8_t secret[16]) {
    std::vector<uint8_t> b;
    b.reserve(6 + 1 + id.size() + 16);
    b.insert(b.end(), kRelayMagic, kRelayMagic + 4);
    b.push_back(kRelayVersion);
    b.push_back(kRelayRegister);
    b.push_back(static_cast<uint8_t>(id.size()));
    b.insert(b.end(), id.begin(), id.end());
    b.insert(b.end(), secret, secret + 16);
    return b;
}

inline std::vector<uint8_t> relay_route_packet(uint64_t token, const std::string& id) {
    std::vector<uint8_t> b(6 + 8);
    for (int i = 0; i < 4; ++i) b[i] = kRelayMagic[i];
    b[4] = kRelayVersion;
    b[5] = kRelayRoute;
    put64(b.data() + 6, token);
    b.push_back(static_cast<uint8_t>(id.size()));
    b.insert(b.end(), id.begin(), id.end());
    return b;
}

inline bool read_relay_registered(const uint8_t* d, size_t n, uint8_t* status) {
    if (n != 7) return false;
    for (int i = 0; i < 4; ++i)
        if (d[i] != kRelayMagic[i]) return false;
    if (d[4] != kRelayVersion || d[5] != kRelayRegistered) return false;
    *status = d[6];
    return true;
}

}  // namespace nxrt::world_link::wire
