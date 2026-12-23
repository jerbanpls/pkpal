// SPDX-License-Identifier: GPL-3.0-or-later
// Performance report: the system block (perf_system.cpp). Logs, once, what the machine is: CPU (cpuid brand, cores, threads), memory, OS
// (Wine/Proton with the Linux kernel when the host kernel is Linux), laptop / desktop / handheld, mains or battery, the power plan, the
// GPU with its driver, PCIe link (current and maximum generation and width), resizable BAR and video memory. Nothing that identifies the
// player: no computer or user name, serial number, MAC address or path.
#pragma once
#include <cstdint>
#include <string>

#include "nxrt/perf_report.h"

namespace nxrt::diag {

void perf_log_system(const perf::GpuFacts& gpu);
// The GPU's PCIe link now: "gen 4 x16 (max gen 4 x16)", or "unknown" (no PCI address, no readable property: Wine's device tree).
std::string perf_pcie_link(const perf::GpuFacts& gpu);

// GPU load as the kernel publishes it, where it does (Adreno's kgsl: /sys/class/kgsl/kgsl-3d0): busy share of the last sampling window
// (0..1) and the clock now and its current ceiling in MHz (0 when not published). False where no such file is readable (every desktop).
struct GpuLoad {
    double busy = 0;
    int mhz = 0, max_mhz = 0;
};
bool perf_gpu_load(GpuLoad* out);

// The memory the system can still give without swapping, in bytes: MemAvailable of /proc/meminfo on Linux and Android, ullAvailPhys on
// Windows; 0 where neither is readable. Reads the source on every call.
uint64_t perf_mem_available();

// This process's memory moved out to swap, in bytes: VmSwap of /proc/self/status on Linux and Android (on a phone that is zram, the
// compressed RAM the system calls RAM Plus or memory extension), which the resident size (memguard) leaves out; 0 on Windows and where
// unreadable. Reads the source on every call.
uint64_t perf_self_swap();

}  // namespace nxrt::diag
