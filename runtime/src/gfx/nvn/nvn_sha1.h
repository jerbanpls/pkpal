// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
// SHA-1 (FIPS 180-4) for the shader keys: a name for a program, not a security measure. Uses the processor's SHA instructions where it has
// them. One object hashes one message: update() any number of times, then finish() once. An object belongs to one thread.
#pragma once
#include <cstddef>
#include <cstdint>

namespace nxrt::nvn::be {

class Sha1 {
public:
    void update(const void* data, size_t size);
    void finish(uint8_t digest[20]);

private:
    uint32_t state_[5] = {0x67452301, 0xEFCDAB89, 0x98BADCFE, 0x10325476, 0xC3D2E1F0};
    uint64_t size_ = 0;      // message bytes so far; size_ % 64 of them wait in block_
    uint8_t block_[64];
};

}  // namespace nxrt::nvn::be
