// SPDX-License-Identifier: GPL-3.0-or-later
// Packet format of the ldn_mitm home-network protocol (UDP and TCP port 11452), used by Atmosphere's
// ldn_mitm on consoles and by the ldn_mitm network mode of Ryujinx. Game-independent: the network id and
// every address come from the caller. Written from the format facts (header, packet types, zero-run
// compression) as documented by Ryujinx's MIT LdnMitm client (LanProtocol.cs) and spacemeowx2/ldn_mitm;
// no code is copied from either.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace nxrt::net::lan {

constexpr uint32_t kMagic = 0x11451400;
constexpr uint16_t kPort = 11452;
constexpr size_t kHeaderSize = 12;
constexpr size_t kBufferSize = 2048;   // largest payload, before and after compression

enum class Type : uint8_t { Scan = 0, ScanResponse = 1, Connect = 2, SyncNetwork = 3 };

// Zero-run compression: a 0 byte is followed by the count (0..255) of further zero bytes.
// compress() returns false when the result would not fit in kBufferSize.
bool compress(const uint8_t* data, size_t n, std::vector<uint8_t>* out);
// Bounded to kBufferSize; a trailing 0 without its count is an error.
bool decompress(const uint8_t* data, size_t n, std::vector<uint8_t>* out);

// One packet with its 12-byte header. The payload is sent compressed when that makes it smaller.
// Returns an empty vector when the payload is larger than kBufferSize.
std::vector<uint8_t> pack(Type type, const uint8_t* payload, size_t n);

struct Packet {
    Type type;
    std::vector<uint8_t> payload;   // decompressed
};

// Parses one whole datagram (UDP). false with *err set on any malformed input.
bool parse(const uint8_t* data, size_t n, Packet* out, std::string* err);

// Splits a TCP byte stream into packets. On malformed input feed() returns false, sets *err and
// drops what it buffered; the caller should then close the connection.
class Reader {
public:
    bool feed(const uint8_t* data, size_t n, std::vector<Packet>* out, std::string* err);
    void reset() { buf_.clear(); }

private:
    std::vector<uint8_t> buf_;
};

}  // namespace nxrt::net::lan
