// SPDX-License-Identifier: GPL-3.0-or-later
// ldn_mitm home-network packets: see lan_proto.h.
#include "lan_proto.h"

#include <cstring>

namespace nxrt::net::lan {

namespace {

uint16_t rd16(const uint8_t* p) { return uint16_t(p[0] | (p[1] << 8)); }
uint32_t rd32(const uint8_t* p) { return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24); }
void wr16(uint8_t* p, uint16_t v) { p[0] = uint8_t(v); p[1] = uint8_t(v >> 8); }
void wr32(uint8_t* p, uint32_t v) { for (int i = 0; i < 4; ++i) p[i] = uint8_t(v >> (8 * i)); }

struct Header {
    uint32_t magic;
    uint8_t type;
    uint8_t compressed;
    uint16_t length;
    uint16_t decompress_length;
};

Header read_header(const uint8_t* p) {
    return Header{rd32(p), p[4], p[5], rd16(p + 6), rd16(p + 8)};
}

// Checks the header and turns its body into a packet.
bool finish(const Header& h, const uint8_t* body, Packet* out, std::string* err) {
    if (h.type > uint8_t(Type::SyncNetwork)) { *err = "unknown packet type"; return false; }
    out->type = Type(h.type);
    if (h.compressed == 0) {
        out->payload.assign(body, body + h.length);
        return true;
    }
    if (h.compressed != 1) { *err = "bad compressed flag"; return false; }
    if (h.decompress_length > kBufferSize) { *err = "decompressed size too large"; return false; }
    if (!decompress(body, h.length, &out->payload)) { *err = "bad compression"; return false; }
    if (out->payload.size() != h.decompress_length) { *err = "decompressed size mismatch"; return false; }
    return true;
}

bool check_header(const Header& h, std::string* err) {
    if (h.magic != kMagic) { *err = "bad magic"; return false; }
    if (h.length > kBufferSize) { *err = "packet too large"; return false; }
    return true;
}

}  // namespace

bool compress(const uint8_t* data, size_t n, std::vector<uint8_t>* out) {
    out->clear();
    size_t i = 0;
    while (i < n) {
        if (out->size() >= kBufferSize) return false;
        uint8_t b = data[i++];
        out->push_back(b);
        if (b != 0) continue;
        uint8_t count = 0;
        while (i < n && data[i] == 0 && count < 255) { ++count; ++i; }
        if (out->size() >= kBufferSize) return false;
        out->push_back(count);
    }
    return true;
}

bool decompress(const uint8_t* data, size_t n, std::vector<uint8_t>* out) {
    out->clear();
    size_t i = 0;
    while (i < n) {
        uint8_t b = data[i++];
        if (out->size() >= kBufferSize) return false;
        out->push_back(b);
        if (b != 0) continue;
        if (i >= n) return false;   // a 0 without its count
        size_t count = data[i++];
        if (out->size() + count > kBufferSize) return false;
        out->insert(out->end(), count, 0);
    }
    return true;
}

std::vector<uint8_t> pack(Type type, const uint8_t* payload, size_t n) {
    if (n > kBufferSize) return {};
    std::vector<uint8_t> packed;
    bool use_packed = n > 0 && compress(payload, n, &packed) && packed.size() < n;
    const uint8_t* body = use_packed ? packed.data() : payload;
    size_t body_len = use_packed ? packed.size() : n;

    std::vector<uint8_t> out(kHeaderSize + body_len, 0);
    wr32(out.data(), kMagic);
    out[4] = uint8_t(type);
    out[5] = use_packed ? 1 : 0;
    wr16(out.data() + 6, uint16_t(body_len));
    wr16(out.data() + 8, use_packed ? uint16_t(n) : 0);
    if (body_len) std::memcpy(out.data() + kHeaderSize, body, body_len);
    return out;
}

bool parse(const uint8_t* data, size_t n, Packet* out, std::string* err) {
    if (n < kHeaderSize) { *err = "short packet"; return false; }
    Header h = read_header(data);
    if (!check_header(h, err)) return false;
    if (n != kHeaderSize + h.length) { *err = "length mismatch"; return false; }
    return finish(h, data + kHeaderSize, out, err);
}

bool Reader::feed(const uint8_t* data, size_t n, std::vector<Packet>* out, std::string* err) {
    buf_.insert(buf_.end(), data, data + n);
    size_t pos = 0;
    while (buf_.size() - pos >= kHeaderSize) {
        Header h = read_header(buf_.data() + pos);
        if (!check_header(h, err)) { buf_.clear(); return false; }
        if (buf_.size() - pos < kHeaderSize + h.length) break;
        Packet p;
        if (!finish(h, buf_.data() + pos + kHeaderSize, &p, err)) { buf_.clear(); return false; }
        out->push_back(std::move(p));
        pos += kHeaderSize + h.length;
    }
    buf_.erase(buf_.begin(), buf_.begin() + long(pos));
    return true;
}

}  // namespace nxrt::net::lan
