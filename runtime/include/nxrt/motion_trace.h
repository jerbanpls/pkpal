// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstdint>

namespace nxrt::motion {
// An empty <log>.motion arms one capture. The hitch monitor drains records off the frame threads.
void start();
void flush();
void stop();
bool active();
void simulation(uint32_t id);
uint32_t latest_sim();
void record(uint32_t id, const char* format, ...);
}  // namespace nxrt::motion
