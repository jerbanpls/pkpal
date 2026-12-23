// SPDX-License-Identifier: GPL-3.0-or-later
#include "nxrt/hipc.h"

#include <cstring>

namespace nxrt::hipc {
namespace {


bool fail_(std::string* err, const char* why) {
    if (err) *err = why;
    return false;
}

// Receive-list entries that follow the raw data: 0 for flags 0 and 1 (inline), 1 for flags 2, flags - 2 for 3 and up.
size_t recv_list_entries(uint32_t flags) {
    if (flags < 2) return 0;
    if (flags == 2) return 1;
    return flags - 2;
}

}  // namespace

bool parse(const uint32_t* words, size_t nwords, Message& out, std::string* err) {
    out = Message{};
    if (err) err->clear();
    if (nwords < 2) return fail_(err, "message shorter than its 2-word header");

    // pos is always <= nwords; every read is preceded by a check against nwords - pos.
    size_t pos = 2;
    const uint32_t h0 = words[0];
    const uint32_t h1 = words[1];
    out.type = static_cast<uint16_t>(h0 & 0xFFFF);
    const size_t n_x = (h0 >> 16) & 0xF;
    const size_t n_a = (h0 >> 20) & 0xF;
    const size_t n_b = (h0 >> 24) & 0xF;
    const size_t n_w = (h0 >> 28) & 0xF;
    const bool special = ((h1 >> 31) & 1u) != 0;
    const uint32_t flags = (h1 >> 10) & 0xF;
    const size_t raw_words = h1 & 0x3FF;

    if (special) {
        if (nwords - pos < 1) return fail_(err, "special header announced but missing");
        const uint32_t sp = words[pos++];
        out.has_pid = (sp & 1u) != 0;
        const size_t n_copy = (sp >> 1) & 0xF;
        const size_t n_move = (sp >> 5) & 0xF;
        if (out.has_pid) {
            if (nwords - pos < 2) return fail_(err, "pid announced but truncated");
            out.pid = uint64_t{words[pos]} | (uint64_t{words[pos + 1]} << 32);
            pos += 2;
        }
        if (nwords - pos < n_copy + n_move) return fail_(err, "copy/move handle list truncated");
        for (size_t i = 0; i < n_copy; ++i) out.copy.push_back(words[pos++]);
        for (size_t i = 0; i < n_move; ++i) out.move.push_back(words[pos++]);
    }

    if (nwords - pos < 2 * n_x) return fail_(err, "X descriptor list truncated");
    for (size_t i = 0; i < n_x; ++i, pos += 2) {
        const uint32_t w0 = words[pos];
        const uint32_t w1 = words[pos + 1];
        PtrDesc d;
        d.addr = uint64_t{w1} | (uint64_t{(w0 >> 6) & 7} << 36) | (uint64_t{(w0 >> 12) & 0xF} << 32);
        d.size = w0 >> 16;
        d.index = w0 & 0xF;
        out.ptrs.push_back(d);
    }

    if (nwords - pos < 3 * (n_a + n_b + n_w)) return fail_(err, "A/B/W descriptor list truncated");
    auto read_map = [&](size_t count, std::vector<BufDesc>& dst) {
        for (size_t i = 0; i < count; ++i, pos += 3) {
            const uint32_t w0 = words[pos];
            const uint32_t w1 = words[pos + 1];
            const uint32_t w2 = words[pos + 2];
            BufDesc d;
            d.size = uint64_t{w0} | (uint64_t{(w2 >> 24) & 0xF} << 32);
            d.addr = uint64_t{w1} | (uint64_t{(w2 >> 2) & 7} << 36) | (uint64_t{(w2 >> 28) & 0xF} << 32);
            d.attr = w2 & 3;
            dst.push_back(d);
        }
    };
    read_map(n_a, out.send);
    read_map(n_b, out.recv);
    read_map(n_w, out.exch);

    // Raw section: leading pad to the next 16-byte boundary (CMIF and response types only), then the rest of raw_words.
    const size_t desc_bytes = pos * 4;
    const size_t pad = has_aligned_raw(out.type) ? (16 - desc_bytes % 16) % 16 : 0;
    if (nwords - pos < raw_words) return fail_(err, "raw data truncated: header size exceeds the words given");
    if (pad > raw_words * 4) return fail_(err, "raw section shorter than its leading alignment padding");
    out.pad_before = static_cast<uint32_t>(pad);
    const uint8_t* raw_bytes = reinterpret_cast<const uint8_t*>(words + pos) + pad;
    out.raw.assign(raw_bytes, raw_bytes + (raw_words * 4 - pad));
    pos += raw_words;

    out.recv_list_flags = flags;
    const size_t n_rl = recv_list_entries(flags);
    if (nwords - pos < 2 * n_rl) return fail_(err, "receive list truncated");
    for (size_t i = 0; i < n_rl; ++i, pos += 2) {
        RecvDesc r;
        r.addr = uint64_t{words[pos]} | (uint64_t{words[pos + 1] & 0xFFFF} << 32);
        r.size = words[pos + 1] >> 16;
        out.recv_list.push_back(r);
    }
    return true;
}

}  // namespace nxrt::hipc
