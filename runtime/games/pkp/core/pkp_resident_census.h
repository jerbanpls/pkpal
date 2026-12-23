// SPDX-License-Identifier: GPL-3.0-or-later
// Read-only creature position census (touch picks the creatures near a tap with it).
#pragma once
#include <cstddef>
#include <cstdint>
namespace nxrt::games::pkp::resident_census {
// Game thread, memory reads only (no census state): the world positions (x, y, z) of the characters (the CharacterStatus records,
// layout::kCharaStatus) within radius of x, z horizontally and not parked off the map, up to max.
std::size_t positions(std::uint64_t main_base, float x, float z, float radius, float (*out)[3], std::size_t max);
}
