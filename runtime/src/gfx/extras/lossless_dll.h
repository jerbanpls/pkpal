// SPDX-License-Identifier: GPL-3.0-or-later
// What a player's Lossless.dll holds for frame generation, read from the file itself: a Windows library whose RCDATA resources are
// shaders. The numbers of the resources and the kind of their bytes decide what can run, never the file's version, so a beta or a
// later release with the same shaders works as it is. Nothing is executed or kept from the file. game-build/android has the same
// reading for its settings card (ui/LosslessDll.kt).
#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <string>

namespace nxrt::extras::lossless {

enum class Kind : uint8_t { None = 0, Dxbc, Spirv, Other };   // the bytes of one resource; Other: neither, or cut short

// LSFG 3.1 is 48 shaders with the numbers 255 to 302 (DXBC), and since some releases the same ones as SPIR-V: 49 higher in half
// precision, 98 higher in full precision. LSFG 4.0 is 32 shaders with the numbers 401 to 432, DXBC only.
inline constexpr uint32_t kV31First = 255, kV31Count = 48, kHalfOffset = 49, kFullOffset = 98;
inline constexpr uint32_t kV40First = 401, kV40Count = 32;
inline constexpr uint32_t kFirst = kV31First, kLast = kV40First + kV40Count - 1;
using Found = std::array<Kind, kLast - kFirst + 1>;           // by number, from kFirst

constexpr uint32_t missing(const Found& f, uint32_t first, uint32_t count, Kind want) {
    uint32_t n = 0;
    for (uint32_t id = first; id < first + count; ++id) n += f[id - kFirst] == want ? 0u : 1u;
    return n;
}

struct Contents {
    uint32_t v40_missing = kV40Count;                          // 0: the set is complete
    uint32_t v31_half_missing = kV31Count, v31_full_missing = kV31Count, v31_dxbc_missing = kV31Count;
    constexpr bool v40() const { return v40_missing == 0; }
    constexpr bool v31_spirv() const { return v31_half_missing == 0 || v31_full_missing == 0; }
    constexpr bool v31() const { return v31_spirv() || v31_dxbc_missing == 0; }
};
constexpr Contents summarise(const Found& f) {
    return {missing(f, kV40First, kV40Count, Kind::Dxbc), missing(f, kV31First + kHalfOffset, kV31Count, Kind::Spirv),
            missing(f, kV31First + kFullOffset, kV31Count, Kind::Spirv), missing(f, kV31First, kV31Count, Kind::Dxbc)};
}

enum class Model : uint8_t { None = 0, V40, V31 };
enum class Wish : uint8_t { Auto = 0, V40, V31 };              // [upscale] frame_generation_model
// The models to try, in order. A chosen model comes first where the file has it; the other one is still behind it, for a driver that
// cannot run the first. 3.1 picks its own shader set: half precision, full precision, translated DXBC last.
constexpr std::array<Model, 2> order(const Contents& c, Wish wish) {
    const Model a = wish == Wish::V31 ? Model::V31 : Model::V40, b = a == Model::V31 ? Model::V40 : Model::V31;
    const bool has_a = a == Model::V40 ? c.v40() : c.v31(), has_b = b == Model::V40 ? c.v40() : c.v31();
    return {has_a ? a : has_b ? b : Model::None, has_a && has_b ? b : Model::None};
}

const char* model_name(Model m);
// Reads the file: false with why (one plain sentence) when it cannot be read as a Windows library. A file that can but has no complete
// set is true with both order() entries None; lacking() says what is missing.
bool inspect(const std::string& path, Contents* out, std::string* why);
bool inspect_bytes(const uint8_t* data, size_t size, Contents* out, std::string* why);
std::string lacking(const Contents& c);

}  // namespace nxrt::extras::lossless
