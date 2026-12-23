// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
// The part of the console's memory map (include/nxrt/memory.h) only memory.cpp uses.
#pragma once

namespace nxrt::mem {

void map_clear();   // forgets every block: all is free again

}  // namespace nxrt::mem
