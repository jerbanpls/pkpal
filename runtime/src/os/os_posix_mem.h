// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
// os_posix_mem.h: the region table of os_posix_mem.cpp for os_posix_blocks.cpp, which takes memory away from blocks the table says are
// committed. Internal to src/os.
#pragma once
#include <cstdint>
#include <mutex>

namespace nxos {

std::mutex& region_mutex();   // the table's lock; the calls below need it held
// Private memory of ours, committed and readable from a to a + size.
bool region_plain(uintptr_t a, uintptr_t size);
bool region_writable(uintptr_t a);
// The host pages of the range get the protection the table holds for them.
bool region_apply(uintptr_t a, uintptr_t size);

}  // namespace nxos
