// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
// Every generated C++ file includes this: the guest context and its helpers, plus what tier 2 of the lifter (lift/tier2/) calls.
#pragma once
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <type_traits>

#include "ctx.h"

// For the small helpers of hot statements: in the very large generated functions the compiler otherwise keeps them as calls.
#ifdef _MSC_VER
#define NX_INLINE __forceinline
#else
#define NX_INLINE inline __attribute__((always_inline))
#endif

#include "cxx_mem.h"
#include "cxx_crc.h"
#include "cxx_float.h"
#include "cxx_simd.h"
#include "cxx_crypto.h"
#include "locals.h"
