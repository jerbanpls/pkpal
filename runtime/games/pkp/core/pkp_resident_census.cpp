// SPDX-License-Identifier: GPL-3.0-or-later
// Read-only creature position census of the game v2.0.1a (the characters' CharacterStatus records).
#include "core/pkp_resident_census.h"

#include <cmath>
#include <cstdint>

#include "core/pkp_guest.h"
#include "core/pkp_layout.h"

namespace nxrt::games::pkp::resident_census {
namespace {

// [base + off] -> holder, [holder] -> the object; 0 when a step is null or unmapped.
std::uint64_t root(std::uint64_t base, std::uint64_t off) {
    const auto addr = base + off;
    if (!guest::ok(addr, sizeof(std::uint64_t))) return 0;
    const auto holder = guest::rd<std::uint64_t>(addr);
    if (!guest::ok(holder, sizeof(std::uint64_t))) return 0;
    const auto object = guest::rd<std::uint64_t>(holder);
    return guest::ok(object, sizeof(std::uint64_t)) ? object : 0;
}

}  // namespace

std::size_t positions(std::uint64_t main_base, float x, float z, float radius, float (*out)[3], std::size_t max) {
    const auto stage = root(main_base, layout::kCharaStatusRoot);
    if (!stage || !guest::ok(stage + layout::kCharaStatus, layout::kCharaCount * layout::kCharaStatusStride)) return 0;
    std::size_t n = 0;
    for (std::uint32_t c = 0; c < layout::kCharaCount && n < max; ++c) {
        const auto pos = stage + layout::kCharaStatus + std::uint64_t{c} * layout::kCharaStatusStride + 0x10;
        const float px = guest::rd<float>(pos), py = guest::rd<float>(pos + 4), pz = guest::rd<float>(pos + 8);
        if (!std::isfinite(px) || !std::isfinite(py) || !std::isfinite(pz) || std::hypot(px - x, pz - z) > radius) continue;
        if (std::fabs(px - 96850.f) < 1.f && std::fabs(py - 100.f) < 1.f && std::fabs(pz - 96850.f) < 1.f) continue;   // parked off the map
        out[n][0] = px, out[n][1] = py, out[n][2] = pz;
        ++n;
    }
    return n;
}

}  // namespace nxrt::games::pkp::resident_census
