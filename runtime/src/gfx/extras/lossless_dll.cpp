// SPDX-License-Identifier: GPL-3.0-or-later
// Reading a Lossless.dll (lossless_dll.h). Every offset in the file is checked before it is followed and every count has a limit, so a
// damaged file ends in a message.
#include "lossless_dll.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <fstream>
#include <vector>

namespace nxrt::extras::lossless {
namespace {

// The choice, checked while this file compiles, on made-up lists of resources.
constexpr Found fill(Found f, uint32_t first, uint32_t count, Kind k) {
    for (uint32_t id = first; id < first + count; ++id) f[id - kFirst] = k;
    return f;
}
constexpr Found kEmpty{};
constexpr Found kOld = fill(kEmpty, kV31First, kV31Count, Kind::Dxbc);                                        // 3.1 as DXBC only
constexpr Found kSpirv = fill(fill(kOld, kV31First + kHalfOffset, kV31Count, Kind::Spirv), kV31First + kFullOffset, kV31Count, Kind::Spirv);
constexpr Found kNew = fill(kOld, kV40First, kV40Count, Kind::Dxbc);                                          // 4.0 beside 3.1 as DXBC
constexpr Found kOnly40 = fill(kEmpty, kV40First, kV40Count, Kind::Dxbc);
constexpr Found kOnlyFull = fill(kEmpty, kV31First + kFullOffset, kV31Count, Kind::Spirv);
constexpr Found kCut40 = fill(kNew, kV40First + kV40Count - 1, 1, Kind::None);                                // one 4.0 shader gone
constexpr Found kBad40 = fill(kNew, kV40First + 3, 1, Kind::Other);                                           // one that is not a shader
constexpr Found kCutHalf = fill(kSpirv, kV31First + kHalfOffset, 1, Kind::None);
constexpr Found kCutAll = fill(fill(kOld, kV31First + 5, 1, Kind::None), kV40First, 3, Kind::Dxbc);
constexpr bool tries(const Found& f, Wish w, Model a, Model b) {
    const std::array<Model, 2> o = order(summarise(f), w);
    return o[0] == a && o[1] == b;
}
static_assert(tries(kNew, Wish::Auto, Model::V40, Model::V31) && tries(kNew, Wish::V40, Model::V40, Model::V31) && tries(kNew, Wish::V31, Model::V31, Model::V40));
static_assert(tries(kSpirv, Wish::Auto, Model::V31, Model::None) && tries(kSpirv, Wish::V40, Model::V31, Model::None) && summarise(kSpirv).v31_spirv());
static_assert(tries(kOld, Wish::Auto, Model::V31, Model::None) && !summarise(kOld).v31_spirv());
static_assert(tries(kOnly40, Wish::Auto, Model::V40, Model::None) && tries(kOnly40, Wish::V31, Model::V40, Model::None));
static_assert(tries(kOnlyFull, Wish::Auto, Model::V31, Model::None));
static_assert(tries(kCut40, Wish::Auto, Model::V31, Model::None) && tries(kBad40, Wish::V40, Model::V31, Model::None));
static_assert(summarise(kCutHalf).v31_spirv() && summarise(kCutHalf).v31_half_missing == 1);
static_assert(tries(kEmpty, Wish::Auto, Model::None, Model::None) && tries(kCutAll, Wish::Auto, Model::None, Model::None));

constexpr size_t kMaxFile = 128u << 20;
constexpr uint32_t kMaxEntries = 4096, kMaxSections = 96;
constexpr uint32_t kRcData = 10, kSubdirectory = 0x80000000u;

struct Pe {
    const uint8_t* p;
    size_t n;
    bool has(uint64_t at, uint64_t len) const { return at <= n && len <= n - at; }
    uint16_t u16(uint64_t at) const { return has(at, 2) ? static_cast<uint16_t>(p[at] | p[at + 1] << 8) : uint16_t{0}; }
    uint32_t u32(uint64_t at) const { return static_cast<uint32_t>(u16(at)) | static_cast<uint32_t>(has(at, 4) ? u16(at + 2) : 0) << 16; }
    uint64_t sections = 0;
    uint32_t section_count = 0;
    // the file offset of len bytes at a memory address of the library; false when no section holds all of them in the file
    bool file_offset(uint32_t rva, uint32_t len, uint64_t* at) const {
        for (uint32_t i = 0; i < section_count; ++i) {
            const uint64_t s = sections + i * 40ull;
            const uint32_t va = u32(s + 12), raw_size = u32(s + 16), raw = u32(s + 20);
            if (rva < va || rva - va >= raw_size || len > raw_size - (rva - va)) continue;
            *at = static_cast<uint64_t>(raw) + (rva - va);
            return has(*at, len);
        }
        return false;
    }
};

// The checksum a DXBC container carries: MD5's rounds over everything after it, with a last block of its own layout.
void md5_block(std::array<uint32_t, 4>& state, const uint8_t* p) {
    static constexpr int kTurn[4][4] = {{7, 12, 17, 22}, {5, 9, 14, 20}, {4, 11, 16, 23}, {6, 10, 15, 21}};
    static const std::array<uint32_t, 64> kSine = [] {
        std::array<uint32_t, 64> t{};
        for (int i = 0; i < 64; ++i) t[static_cast<size_t>(i)] = static_cast<uint32_t>(std::floor(std::fabs(std::sin(i + 1.0)) * 4294967296.0));
        return t;
    }();
    uint32_t w[16];
    for (int i = 0; i < 16; ++i) w[i] = static_cast<uint32_t>(p[i * 4]) | static_cast<uint32_t>(p[i * 4 + 1]) << 8 | static_cast<uint32_t>(p[i * 4 + 2]) << 16 | static_cast<uint32_t>(p[i * 4 + 3]) << 24;
    auto [a, b, c, d] = state;
    for (int i = 0; i < 64; ++i) {
        const int round = i / 16;
        const uint32_t f = round == 0 ? (b & c) | (~b & d) : round == 1 ? (d & b) | (~d & c) : round == 2 ? b ^ c ^ d : c ^ (b | ~d);
        const int g = round == 0 ? i : round == 1 ? (5 * i + 1) % 16 : round == 2 ? (3 * i + 5) % 16 : (7 * i) % 16;
        const uint32_t next = b + std::rotl(a + f + kSine[static_cast<size_t>(i)] + w[g], kTurn[round][i % 4]);
        a = d;
        d = c;
        c = b;
        b = next;
    }
    state[0] += a;
    state[1] += b;
    state[2] += c;
    state[3] += d;
}
std::array<uint32_t, 4> dxbc_checksum(const uint8_t* p, uint32_t n) {
    std::array<uint32_t, 4> state = {0x67452301u, 0xefcdab89u, 0x98badcfeu, 0x10325476u};
    uint32_t at = 0;
    for (; n - at >= 64; at += 64) md5_block(state, p + at);
    const uint32_t rest = n - at, bits = n * 8, tail = n * 2 | 1;
    uint8_t last[64] = {};
    const auto word = [&](int o, uint32_t v) { for (int i = 0; i < 4; ++i) last[o + i] = static_cast<uint8_t>(v >> (8 * i)); };
    if (rest >= 56) {
        std::memcpy(last, p + at, rest);
        last[rest] = 0x80;
        md5_block(state, last);
        std::memset(last, 0, sizeof last);
    } else {
        std::memcpy(last + 4, p + at, rest);
        last[4 + rest] = 0x80;
    }
    word(0, bits);
    word(60, tail);
    md5_block(state, last);
    return state;
}

// A shader's container as its header describes it: whole, with every part inside and the checksum right. The library translates these
// and trusts them: a damaged one can end the process there.
bool whole_dxbc(const Pe& f, uint64_t at, uint32_t size) {
    if (size < 32) return false;
    const uint32_t total = f.u32(at + 24), parts = f.u32(at + 28);
    if (total > size || total < 32 || parts == 0 || parts > 64 || 32ull + parts * 4ull > total) return false;
    for (uint32_t i = 0; i < parts; ++i) {
        const uint32_t o = f.u32(at + 32 + i * 4ull);
        if (o % 4 || o > total || total - o < 8 || f.u32(at + o + 4) > total - o - 8) return false;
    }
    if (!(f.u32(at + 4) | f.u32(at + 8) | f.u32(at + 12) | f.u32(at + 16))) return true;   // written without one
    const std::array<uint32_t, 4> sum = dxbc_checksum(f.p + at + 20, total - 20);
    for (uint32_t i = 0; i < 4; ++i)
        if (sum[i] != f.u32(at + 4 + i * 4ull)) return false;
    return true;
}

Kind kind_of(const Pe& f, uint64_t at, uint32_t size) {
    if (!size) return Kind::None;
    if (size >= 4 && std::memcmp(f.p + at, "DXBC", 4) == 0) return whole_dxbc(f, at, size) ? Kind::Dxbc : Kind::Other;
    if (size >= 20 && size % 4 == 0 && f.u32(at) == 0x07230203u) return Kind::Spirv;
    return Kind::Other;
}

}  // namespace

const char* model_name(Model m) { return m == Model::V40 ? "LSFG 4.0" : m == Model::V31 ? "LSFG 3.1" : "none"; }

bool inspect_bytes(const uint8_t* data, size_t size, Contents* out, std::string* why) {
    *out = {};
    Pe f{data, size};
    const uint32_t pe = f.u32(0x3C);
    if (f.u16(0) != 0x5A4D || !f.has(pe, 24) || f.u32(pe) != 0x00004550) { *why = "the file is not a Windows library"; return false; }
    const uint64_t opt = pe + 24ull;
    const uint16_t opt_size = f.u16(pe + 20ull), magic = f.u16(opt);
    f.section_count = f.u16(pe + 6ull);
    f.sections = opt + opt_size;
    const uint64_t dirs = opt + (magic == 0x20B ? 112 : 96);         // PE32+ or PE32: the data directories follow the fixed part
    if ((magic != 0x20B && magic != 0x10B) || f.section_count > kMaxSections || !f.has(f.sections, f.section_count * 40ull) ||
        dirs + 24 > f.sections || f.u32(dirs - 4) < 3) {
        *why = "the file is damaged (its headers do not fit)";
        return false;
    }
    const uint32_t rsrc = f.u32(dirs + 16), rsrc_size = f.u32(dirs + 20);
    uint64_t base = 0;
    if (!rsrc || rsrc_size < 16) return true;                         // a library without resources: nothing in it for us
    if (!f.file_offset(rsrc, 16, &base)) { *why = "the file is damaged (its resources are outside of it)"; return false; }
    // three levels: type, number, language. Each table is a header of 16 bytes and entries of 8, the named ones first.
    const auto entries = [&](uint32_t dir) {
        const uint64_t t = base + dir;
        return f.has(t, 16) ? static_cast<uint32_t>(f.u16(t + 12)) + f.u16(t + 14) : 0u;
    };
    Found found{};
    const uint32_t types = entries(0);
    if (types > kMaxEntries) { *why = "the file is damaged (its resource table is not one)"; return false; }
    for (uint32_t i = 0; i < types; ++i) {
        const uint64_t e = base + 16 + i * 8ull;
        const uint32_t type = f.u32(e), dir = f.u32(e + 4);
        if (!f.has(e, 8) || type != kRcData || !(dir & kSubdirectory)) continue;
        const uint32_t list = dir & ~kSubdirectory, count = entries(list);
        if (count > kMaxEntries) { *why = "the file is damaged (its resource list is not one)"; return false; }
        for (uint32_t k = 0; k < count; ++k) {
            const uint64_t ne = base + list + 16 + k * 8ull;
            const uint32_t id = f.u32(ne), lang = f.u32(ne + 4);
            if (!f.has(ne, 8) || id < kFirst || id > kLast || !(lang & kSubdirectory)) continue;
            const uint32_t langs = lang & ~kSubdirectory;
            if (!entries(langs)) continue;
            const uint32_t leaf = f.u32(base + langs + 16 + 4);
            if ((leaf & kSubdirectory) || !f.has(base + leaf, 16)) continue;
            const uint32_t rva = f.u32(base + leaf), len = f.u32(base + leaf + 4);
            uint64_t at = 0;
            found[id - kFirst] = f.file_offset(rva, len, &at) ? kind_of(f, at, len) : Kind::Other;
        }
    }
    *out = summarise(found);
    return true;
}

bool inspect(const std::string& path, Contents* out, std::string* why) {
    *out = {};
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    const std::streamoff size = in ? static_cast<std::streamoff>(in.tellg()) : -1;
    if (size < 0) { *why = "the file cannot be opened"; return false; }
    if (static_cast<uint64_t>(size) > kMaxFile) { *why = "the file is too large to be a Lossless.dll"; return false; }
    std::vector<uint8_t> bytes(static_cast<size_t>(size));
    in.seekg(0);
    if (size && !in.read(reinterpret_cast<char*>(bytes.data()), size)) { *why = "the file cannot be read"; return false; }
    return inspect_bytes(bytes.data(), bytes.size(), out, why);
}

std::string lacking(const Contents& c) {
    return "it has no complete set of frame generation shaders (LSFG 4.0 lacks " + std::to_string(c.v40_missing) + " of " +
           std::to_string(kV40Count) + ", LSFG 3.1 lacks " + std::to_string(std::min({c.v31_dxbc_missing, c.v31_half_missing, c.v31_full_missing})) +
           " of " + std::to_string(kV31Count) + ")";
}

}  // namespace nxrt::extras::lossless
