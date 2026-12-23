// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
#pragma once

namespace nx {

// LDAPR and its kin: a C acquire load, on purpose weaker than ctx.h ldar* (it may complete before an earlier STLR to another address).
template <typename T>
NX_INLINE T ld_acq(uint64_t a) {
    return __atomic_load_n(reinterpret_cast<const T *>(static_cast<uintptr_t>(a)), __ATOMIC_ACQUIRE);
}

}  // namespace nx
