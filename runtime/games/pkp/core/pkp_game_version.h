// SPDX-License-Identifier: GPL-3.0-or-later
// Game layer: the build of the game's main this library is for, and the wrappers every main address in the game layer is written with.
// Supported: game version 3.0.0 only (main build 24b7f279..., core/pkp_data.cpp main_build). Main of another build stops the boot with a
// message (game-build/src/pkp_main.cpp).
//
//   M(off)        an offset in main (a function, an instruction, a global): base + M(off) is the address
//   A(addr)       an absolute address in main (0x71...; main is mapped at 0x7100000000)
//
// The wrappers return their argument. They mark what moves with the game's code: tools/version_map finds them when the game updates.
// Values in code are 3.0.0's. The comments' addresses are partly older: much of the game was first read in 2.0.1a, and a file or a line
// that says so gives that build's addresses.
#pragma once
#include <cstdint>

namespace nxrt::games::pkp {

inline constexpr uint64_t kMainBase = 0x7100000000ull;

consteval uint64_t M(uint64_t off) { return off; }
consteval uint64_t A(uint64_t addr) { return addr; }

}  // namespace nxrt::games::pkp
