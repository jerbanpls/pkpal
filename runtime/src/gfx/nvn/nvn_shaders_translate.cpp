// SPDX-License-Identifier: GPL-3.0-or-later
// A shader block the cache has no translation for, translated the moment the game first uses it ([nvn] translator).
#include "nvn_shaders_internal.h"

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <mutex>

#include <nxrt/config.h>
#include <nxrt/log.h>
#include <nxrt/run_tool.h>

namespace nxrt::nvn::be::shader_files {

// [nvn] translator (NXRT_NVN_TRANSLATOR): the shader translator's executable, set by the launcher and by the phone app to the one they
// ship. A block the cache has no translation for (a cache made before the setup read every container, or a block the game builds itself)
// is translated the first time it is used, and the program waits for it: one stutter instead of a draw left out for the whole session
// (black pictures, #964). The SPIR-V is used for this session only; the block also went to [nvn] dump_missing, from which the launcher
// or the app put it into the cache with its results row before the next start. Empty (the default without a launcher): misses stay
// misses, as before. One translation at a time.
bool translate_now(const std::string& hash, const uint8_t* code, uint32_t code_size, const uint8_t* control, uint32_t control_size,
                   const std::string& cache_dir, std::string& spirv, std::string& resources) {
    static const std::string exe = nxrt::config_get_str("nvn", "translator", "");
    // off for the rest of the session once the translator could not start or ran out of time: a translator that hangs would cost the
    // timeout on the game's thread for every missing block (a block takes 0.14 to 1.56 s on a Tensor G2)
    static std::atomic<bool> off{false};
    if (exe.empty() || off.load()) return false;
    static std::mutex mu;
    std::lock_guard<std::mutex> lk(mu);
    if (off.load()) return false;   // again: a block that waited for the lock while the one before it timed out
    const std::filesystem::path tmp = std::filesystem::path(cache_dir).parent_path() / "translate_now";
    std::error_code ec;
    std::filesystem::create_directories(tmp, ec);
    const std::string code_p = (tmp / ("code_" + hash + ".bin")).string(), ctrl_p = (tmp / ("ctrl_" + hash + ".bin")).string(),
                      spv_p = (tmp / (hash + ".spv")).string();
    std::ofstream(code_p, std::ios::binary | std::ios::trunc).write(reinterpret_cast<const char*>(code), code_size);
    std::ofstream(ctrl_p, std::ios::binary | std::ios::trunc).write(reinterpret_cast<const char*>(control), control_size);
    const auto t0 = std::chrono::steady_clock::now();
    std::string out;
    int rc = -1;
    // single-block mode of tools/shaders/harness (SingleBlock.cs): "<stage> <status> ..." then "resources: <record>"
    const bool ran = nxrt::run_tool({exe, code_p, ctrl_p, "-o", spv_p}, 20000, &out, &rc);
    const long long ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
    if (!ran && !off.exchange(true)) NXLOG_W("nvn", "the shader translator did not start or did not finish: first-use translation is off for this session");
    if (ran && rc == 0) {
        std::ifstream f(spv_p, std::ios::binary);
        spirv.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
        for (size_t p = 0; p < out.size();) {
            size_t e = out.find('\n', p);
            if (e == std::string::npos) e = out.size();
            std::string line = out.substr(p, e - p);
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (line.rfind("resources: ", 0) == 0) resources = line.substr(11);
            p = e + 1;
        }
    }
    for (const std::string& f : {code_p, ctrl_p, spv_p}) std::filesystem::remove(f, ec);
    std::filesystem::remove(tmp, ec);   // the folder too (only when empty): nothing of it stays in the cache between misses
    if (spirv.empty()) {
        NXLOG_W("nvn", "shader %s: the translator (%s) gave no SPIR-V (exit %d%s, %lld ms)", hash.c_str(), exe.c_str(), rc, ran ? "" : ", not run or timed out", ms);
        return false;
    }
    NXLOG_I("nvn", "shader %s: translated now, the draw waited %lld ms (%zu bytes of SPIR-V)", hash.c_str(), ms, spirv.size());
    return true;
}

}  // namespace nxrt::nvn::be::shader_files
