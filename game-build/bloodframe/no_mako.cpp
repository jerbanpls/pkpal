// SPDX-License-Identifier: GPL-3.0-or-later
// Stands in for Bloodframe's bb_mako.cpp: the MAKO-FG back end is not part of this build, so asking for it is refused like any other
// back end that cannot start.
#include "bb_mako.hpp"

#include <stdexcept>
#include <unistd.h>

namespace BbMako {
LSFG::BackendDiagnostics initialize(const BbLsfgConfig&, const char*, BbLsfgInfo*) { throw std::runtime_error("MAKO-FG is not in this build"); }
int create(AHardwareBuffer*, AHardwareBuffer*, AHardwareBuffer* const*, uint32_t, uint32_t, uint32_t, int32_t) { return -1; }
void present(int, int input_fd, uint32_t, BbLsfgPresent*) {
    if (input_fd >= 0) close(input_fd);
    throw std::runtime_error("MAKO-FG is not in this build");
}
bool syncFd() { return false; }
bool half() { return false; }
std::string reason() { return {}; }
bool wait(int, uint64_t) { return false; }
void destroy(int) {}
void shutdown() {}
}  // namespace BbMako
