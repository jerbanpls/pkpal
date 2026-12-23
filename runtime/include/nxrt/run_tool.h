// SPDX-License-Identifier: GPL-3.0-or-later
// Running a helper program from the runtime and waiting for it: its standard output comes back as text. Used for the shader translator
// when a shader the cache does not have is first used ([nvn] translator, nvn_shaders.cpp).
#pragma once
#include <string>
#include <vector>

namespace nxrt {

// argv[0] is the program's path. Waits at most timeout_ms (the program is then ended). The exit code goes to *code; false when the
// program could not be started or ran out of time. Standard error is not read.
bool run_tool(const std::vector<std::string>& argv, unsigned timeout_ms, std::string* out, int* code);

}  // namespace nxrt
