// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
// Bytes nobody can guess (room codes, relay tokens, challenges, salts), from the operating system only: nxrt/entropy.h falls back to a weak
// stream when that fails and can be seeded by the test tooling, neither of which may happen here.
#pragma once
#include <windows.h>
#include <bcrypt.h>

#include <cstddef>

#pragma comment(lib, "bcrypt")

namespace nxrt::vnet {

inline bool secure_random(void* p, size_t n) {   // false: p holds nothing usable
    return BCRYPT_SUCCESS(BCryptGenRandom(nullptr, static_cast<PUCHAR>(p), static_cast<ULONG>(n), BCRYPT_USE_SYSTEM_PREFERRED_RNG));
}

}  // namespace nxrt::vnet
