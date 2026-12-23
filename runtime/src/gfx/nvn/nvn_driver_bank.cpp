// SPDX-License-Identifier: GPL-3.0-or-later
// NVN driver constant bank c[0] (declarations in nvn_driver_bank.h).
#include "nvn_driver_bank.h"

#include <algorithm>
#include <cstring>

namespace nxrt::nvn::be {
namespace {

// One table row at byte `off`: address, then the size (clamped to 32 bits). A row that would run off the bank is left out.
void write_row(uint8_t* d, uint32_t off, const DriverRange& r) {
    constexpr uint32_t kRowBytes = 12;
    if (off > kDriverBankBytes - kRowBytes) return;
    const uint32_t size = static_cast<uint32_t>(std::min<uint64_t>(r.size, UINT32_MAX));
    std::memcpy(d + off, &r.addr, sizeof r.addr);
    std::memcpy(d + off + sizeof r.addr, &size, sizeof size);
}

void put_handle(uint8_t* d, uint32_t off, uint64_t h) {
    if (off + 4 > kDriverBankBytes) return;
    const uint32_t lo = static_cast<uint32_t>(h);   // the 32-bit hardware handle (texture id | sampler id << 20)
    std::memcpy(d + off, &lo, 4);
}

}  // namespace

Nvn2ComputeTable nvn2_compute_table(const ControlSection& c) {
    Nvn2ComputeTable t;
    t.ubo0 = 0x10;
    t.ssbo0 = t.ubo0 + 0x10 * c.table.uniform_blocks;
    t.tex0 = t.ssbo0 + 0x10 * c.table.storage_blocks;
    t.img0 = t.tex0 + 8 * c.table.textures;
    t.end = t.img0 + 8 * c.table.images;
    return t;
}

uint32_t fill_driver_bank_nvn2_compute(uint8_t* d, const ControlSection& c, const DriverRange ubo[16], const DriverRange ssbo[16],
                                       const uint64_t tex[64], const uint64_t img[16]) {
    std::memset(d, 0, kDriverBankBytes);
    const Nvn2ComputeTable t = nvn2_compute_table(c);
    for (int n = 0; n < std::min<int>(c.table.uniform_blocks, 16); ++n) write_row(d, t.ubo0 + 0x10 * n, ubo[n]);
    for (int n = 0; n < std::min<int>(c.table.storage_blocks, 16); ++n) write_row(d, t.ssbo0 + 0x10 * n, ssbo[n]);
    for (int n = 0; n < std::min<int>(c.table.textures, 64); ++n) put_handle(d, t.tex0 + 8 * n, tex[n]);
    for (int n = 0; n < std::min<int>(c.table.images, 16); ++n) put_handle(d, t.img0 + 8 * n, img[n]);
    return static_cast<uint32_t>(std::min<int>(t.end, kDriverBankBytes));
}

uint32_t fill_driver_bank_graphics(uint8_t* d, int nvn_stage, const DriverRange ssbo[16], uint32_t base_instance) {
    std::memset(d, 0, kDriverBankBytes);
    // NVN stage -> hardware stage (Ryujinx's order): vertex 0, tess control 1, tess evaluation 2, geometry 3, fragment 4
    static const int kHw[5] = {0, 4, 3, 1, 2};
    if (nvn_stage >= 0 && nvn_stage < 5)
        for (int n = 0; n < 16; ++n) write_row(d, 0x110 + 0x100 * kHw[nvn_stage] + 0x10 * n, ssbo[n]);
    std::memcpy(d + kDriverBankPointSize, &kDriverBankMaxPointSize, 4);
    std::memcpy(d + kDriverBankBaseInstance, &base_instance, 4);
    return kDriverBankBaseInstance + 4;
}

}  // namespace nxrt::nvn::be
