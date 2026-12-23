// SPDX-License-Identifier: GPL-3.0-or-later
// World server: a talk's texts resolved for its causer (pkp_world_talk_text.h).
#include "world/server/pkp_world_talk_text.h"

#include <cstring>

#include "core/pkp_guest.h"
#include "core/pkp_layout.h"

namespace nxrt::games::pkp::world::server::talk_text {
namespace {

namespace L = layout;

// Scratch for one expansion: the argument list, the text (raw in, expanded out); the callee's stack goes below it.
constexpr uint64_t kArgsAt = 0x10, kOutAt = 0x100, kRoom = kOutAt + L::kTextBuf + 0x100;
constexpr uint64_t kRefArgs = 0x10, kRefCount = 0x18, kArgBytes = 0x88;
constexpr unsigned kArgsMax = 6;
constexpr const char* kNameTag = "<pname;";   // the player's name: <pname;N>

std::string read_str(uint64_t p, size_t max) {
    std::string s;
    if (!guest::ok(p, 1)) return s;
    for (size_t i = 0; i < max && guest::ok(p + i, 1); ++i) {
        const char ch = guest::rd<char>(p + i);
        if (!ch) break;
        s.push_back(ch);
    }
    return s;
}

// The text ref's 0x88-byte args as the expansion takes them (the conversion 0xa80a40 makes, layout kTextExpand).
unsigned put_args(uint64_t base, uint64_t ref, uint64_t out) {
    const uint64_t a = guest::rd<uint64_t>(ref + kRefArgs);
    uint64_t n = guest::rd<uint64_t>(ref + kRefCount);
    if (!a || !n || !guest::ok(a, kArgBytes)) return 0;
    if (n > kArgsMax) n = kArgsMax;
    unsigned k = 0;
    for (uint64_t i = 0; i < n && guest::ok(a + i * kArgBytes, kArgBytes); ++i) {
        const uint64_t e = a + i * kArgBytes, d = out + k * L::kTextArgSize;
        const uint32_t t = guest::rd<uint32_t>(e);
        if (t == 0xffffffffu) continue;
        uint32_t type = 1;
        uint64_t v = 0;
        if (t == 6) type = 5, v = guest::rd<uint64_t>(e + 8);
        else if (t == 7) type = 5, v = e + 8;
        else if (t == 0) v = guest::rd<uint32_t>(e + 8);
        else if (t <= 4) v = guest::rd<uint16_t>(e + 8);
        guest::wr<uint64_t>(d, base + L::kTextArgVtable);
        guest::wr<uint64_t>(d + 8, type);
        guest::wr<uint64_t>(d + 16, v);
        ++k;
    }
    return k;
}

}  // namespace

bool resolve(::Ctx* c, uint64_t base, unsigned lane, uint64_t ref, const std::string& causer_name, proto::TextPair* out, std::string* why) {
    if (lane > 1 || !guest::ok(ref, 0x20)) {
        *why = lane > 1 ? "no window slot " + std::to_string(lane) + " for the expansion" : "no text ref";
        return false;
    }
    const uint64_t s = guest::scratch(c, kRoom);
    const uint64_t raw = guest::call(c, base + L::kTextLookup, ref, 0, 0, 0, 0, s);
    out->raw = read_str(raw, proto::kTextMax);
    if (out->raw.empty()) {
        *why = "the game has no text for it";
        return false;
    }
    const unsigned n = put_args(base, ref, s + kArgsAt);
    // The player-name tags: the causer's (join) name, put in before the expansion. The game's own resolver (0xead130) reads the name of
    // the window slot's player, which on a server is its own save's (lane 0) or a member record nobody fills (lane 1: the guest name
    // "Ditto", text 0x4a); swapping the save's name tables in did not reach it for lane 1 (P5b runs 3-4).
    std::string in = out->raw;
    unsigned names = 0;
    if (!causer_name.empty())
        for (size_t at = in.find(kNameTag); at != std::string::npos; at = in.find(kNameTag, at)) {
            const size_t end = in.find('>', at);
            if (end == std::string::npos) break;
            in.replace(at, end + 1 - at, causer_name);
            at += causer_name.size();
            ++names;
        }
    if (in.size() >= L::kTextBuf) in.resize(L::kTextBuf - 1);
    // In place, as its caller 0xa80a40 calls it (x2 == x4, the text copied there first): with apart buffers it writes nothing
    // (P5b run 1, every text came back empty).
    std::memcpy(reinterpret_cast<void*>(s + kOutAt), in.c_str(), in.size() + 1);
    guest::call_n<8>(c, base + L::kTextExpand, {0, lane, s + kOutAt, L::kTextBuf, s + kOutAt, s + kArgsAt, n, 0}, s);
    out->expanded = read_str(s + kOutAt, proto::kTextMax);
    if (names) *why = std::to_string(names) + " player-name tags given the causer's name";
    return true;
}

}  // namespace nxrt::games::pkp::world::server::talk_text
