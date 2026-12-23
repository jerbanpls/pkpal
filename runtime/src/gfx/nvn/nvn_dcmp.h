// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
// Depth comparison on a colour texture: the console compares against the texture's red value, Vulkan wants a depth
// picture. Red of one texel, and which of a few depth pictures stands in for it. No state and no Vulkan calls, so the tests can call it.
#pragma once

#include <vulkan/vulkan_core.h>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iterator>

#include "extras/hdr_math.h"
#include "nvn_small_float.h"

namespace nxrt::nvn::be {

// Different red values that get a depth picture of their own. Chosen, not measured: the game's pictures are black or white, which leaves six
// places for values in between; one more costs a few tiny pictures.
constexpr int kDcmpMaxValues = 8;

// Where a texel keeps red: `bits` bits from byte `at` on, lowest first, and what they mean.
struct RedStorage {
    enum Code : uint8_t { Unorm, Snorm, Srgb, Float } code;
    uint8_t at, bits;
    VkFormat formats[4];             // unused places: VK_FORMAT_UNDEFINED
};
inline constexpr RedStorage kRedStorage[] = {
    {RedStorage::Unorm, 0, 8, {VK_FORMAT_R8_UNORM, VK_FORMAT_R8G8_UNORM, VK_FORMAT_R8G8B8_UNORM, VK_FORMAT_R8G8B8A8_UNORM}},
    {RedStorage::Srgb, 0, 8, {VK_FORMAT_R8_SRGB, VK_FORMAT_R8G8_SRGB, VK_FORMAT_R8G8B8_SRGB, VK_FORMAT_R8G8B8A8_SRGB}},
    {RedStorage::Snorm, 0, 8, {VK_FORMAT_R8_SNORM, VK_FORMAT_R8G8_SNORM, VK_FORMAT_R8G8B8A8_SNORM}},
    {RedStorage::Unorm, 2, 8, {VK_FORMAT_B8G8R8_UNORM, VK_FORMAT_B8G8R8A8_UNORM}},
    {RedStorage::Srgb, 2, 8, {VK_FORMAT_B8G8R8_SRGB, VK_FORMAT_B8G8R8A8_SRGB}},
    {RedStorage::Unorm, 0, 10, {VK_FORMAT_A2B10G10R10_UNORM_PACK32}},
    {RedStorage::Unorm, 0, 16, {VK_FORMAT_R16_UNORM, VK_FORMAT_R16G16_UNORM, VK_FORMAT_R16G16B16A16_UNORM}},
    {RedStorage::Float, 0, 16, {VK_FORMAT_R16_SFLOAT, VK_FORMAT_R16G16_SFLOAT, VK_FORMAT_R16G16B16A16_SFLOAT}},
    {RedStorage::Float, 0, 32, {VK_FORMAT_R32_SFLOAT, VK_FORMAT_R32G32_SFLOAT, VK_FORMAT_R32G32B32A32_SFLOAT}},
};

inline float read_red(const RedStorage& s, const uint8_t* px) {
    uint32_t raw;
    std::memcpy(&raw, px + s.at, sizeof raw);
    const uint32_t top = ~0u >> (32 - s.bits);     // all bits of the channel set
    raw &= top;
    if (s.code == RedStorage::Float) return s.bits == 16 ? half_to_float(static_cast<uint16_t>(raw)) : std::bit_cast<float>(raw);
    if (s.code == RedStorage::Snorm) return raw > top / 2 ? 0.0f : static_cast<float>(raw) / static_cast<float>(top / 2);   // negative: below the range
    const float part = static_cast<float>(raw) / static_cast<float>(top);
    return s.code == RedStorage::Srgb ? extras::srgb_eotf(part) : part;
}

// The channel named R of the texel at px (at least 16 readable bytes), 0 to 1. ok = false and 1.0 (lit) for a format without a row above.
inline float dcmp_red(VkFormat f, const uint8_t* px, bool* ok) {
    const auto row = std::ranges::find_if(kRedStorage, [f](const RedStorage& s) { return std::ranges::find(s.formats, f) != std::end(s.formats); });
    *ok = f != VK_FORMAT_UNDEFINED && row != std::end(kRedStorage);
    const float red = *ok ? read_red(*row, px) : 1.0f;
    return std::isnan(red) ? 1.0f : std::clamp(red, 0.0f, 1.0f);
}

// The values that have a depth picture. An index stays valid while the program runs.
struct DcmpValues {
    float v[kDcmpMaxValues] = {};
    int used = 0;

    // The index of x, kept now if it is new and there is room (added); else of the nearest kept value, the lower index on a tie.
    int slot(float x, bool* added = nullptr) {
        const auto end = v + used;
        const bool add = used < kDcmpMaxValues && std::find(v, end, x) == end;
        if (added) *added = add;
        if (add) {
            v[used] = x;
            return used++;
        }
        return static_cast<int>(std::min_element(v, end, [x](float a, float b) { return std::fabs(a - x) < std::fabs(b - x); }) - v);
    }
};

}  // namespace nxrt::nvn::be
