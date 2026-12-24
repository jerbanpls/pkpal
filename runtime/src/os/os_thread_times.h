// SPDX-License-Identifier: GPL-3.0-or-later
// CPU time of every thread of this process, on Linux and Android (os_posix_diag.cpp): the kernel's list, so it has the threads the runtime did
// not start too (a Vulkan driver's, Java's). For the thread CPU table (diag/thread_cpu.cpp) and the phone's thread placement
// (os_android_perfhint.cpp).
#pragma once

#if defined(__linux__)
#include <cstdint>
#include <vector>

namespace nxrt::os {

struct ThreadTimes {
    int32_t tid = 0;        // the kernel's thread id
    char name[16] = {};     // as log_set_thread_name gave it, cut to 15 characters
    uint64_t cpu_ns = 0;    // user and kernel time
    uint64_t wait_ns = 0;   // time it was ready to run while no processor was free for it (0 when the kernel does not say)
};

std::vector<ThreadTimes> thread_times();   // empty when /proc/self/task cannot be read

}  // namespace nxrt::os
#endif
