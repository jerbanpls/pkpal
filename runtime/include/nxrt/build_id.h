// SPDX-License-Identifier: GPL-3.0-or-later
// The identity of the binary the runtime is linked into (the game exe, or the runtime library when it is a DLL / shared object): two
// processes with the same id run the same build. For peers that must run exactly the same build (the world link's handshake). Windows:
// the PE image's CodeView record (PDB GUID + age, new at every link), else its header's TimeDateStamp + SizeOfImage. Linux: the ELF
// GNU build-id note. Elsewhere, or when the binary has neither: "unknown" (logged once), which matches only another "unknown".
#pragma once
#include <string>

namespace nxrt {

// A short ASCII string ("pe-<hex>", "elf-<hex>" or "unknown"), worked out once; any thread.
const std::string& runtime_build_id();

}  // namespace nxrt
