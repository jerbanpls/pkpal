// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKP2NX contributors
// Copyright (C) 2026 PKPal contributors
// LZ4 raw blocks (from PKP2NX, src/common/codec.c), for memory that is packed while the game does not use it (src/os/os_posix_blocks.cpp).
// No allocation, no lock and no library call: unpacking runs in the fault handler.
#pragma once
#include <cstddef>
#include <cstdint>

namespace nxrt::mem::lz4 {

constexpr size_t kMaxIn = 0x10000;       // most input bytes of one pack
constexpr size_t kTable = 1u << 12;      // entries of the work table

// The unpacked size, or a negative number when the block is damaged or dst too small.
long unpack(const uint8_t* src, size_t n, uint8_t* dst, size_t cap);
// The packed size, or 0 when it does not fit in cap.
size_t pack(const uint8_t* src, size_t n, uint8_t* dst, size_t cap, uint16_t (&table)[kTable]);

}  // namespace nxrt::mem::lz4
