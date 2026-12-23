// SPDX-License-Identifier: GPL-3.0-or-later
#include "nxrt/motion_trace.h"
#include "nxrt/log.h"

#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <mutex>
#include <string>
#include <utility>

namespace nxrt::motion {
namespace {
constexpr size_t kBatchBytes = 512 * 1024;
struct Trace {
    std::atomic<bool> enabled{false};
    std::atomic<uint32_t> sim{0};
    std::mutex mu;
    std::string pending, writing;
    unsigned dropped{};
    std::FILE* file{};
    double until{};
};
Trace& trace() {
    static Trace* t = new Trace;
    return *t;
}
}  // namespace

void start() {
    auto& t = trace();
    if (t.file || !*log_path()) return;
    const std::string path = std::string(log_path()) + ".motion";
    auto* file = std::fopen(path.c_str(), "r+b");
    if (!file) return;
    if (std::fseek(file, 0, SEEK_END) || std::ftell(file) != 0) {
        std::fclose(file);
        return;
    }
    t.file = file;
    t.pending.reserve(kBatchBytes);
    t.writing.reserve(kBatchBytes);
    t.until = log_elapsed() + 300.0;
    t.sim = 0;
    std::fputs("# log_seconds sim_id event fields (sim_id 0 = unavailable)\n", file);
    std::fflush(file);
    t.enabled = true;
    NXLOG_I("motion", "Recording up to 300 s to %s", path.c_str());
}

bool active() { return trace().enabled.load(std::memory_order_relaxed); }
void simulation(uint32_t id) { trace().sim.store(id, std::memory_order_relaxed); }
uint32_t latest_sim() { return trace().sim.load(std::memory_order_relaxed); }

void record(uint32_t id, const char* format, ...) {
    auto& t = trace();
    char line[512];
    const int prefix = std::snprintf(line, sizeof line, "%.6f %u ", log_elapsed(), id);
    if (prefix < 0 || size_t(prefix) >= sizeof line) return;
    va_list args;
    va_start(args, format);
    const int n = std::vsnprintf(line + prefix, sizeof line - prefix, format, args);
    va_end(args);
    std::lock_guard<std::mutex> lock(t.mu);
    if (!t.enabled) return;
    if (n < 0 || size_t(n) >= sizeof line - prefix || t.pending.size() + prefix + n + 1 > kBatchBytes) {
        ++t.dropped;
        return;
    }
    t.pending.append(line, prefix + n);
    t.pending.push_back('\n');
}

// Only the monitor touches the file, including the final drain after the worker joins.
void flush() {
    auto& t = trace();
    if (!t.file) return;
    unsigned dropped;
    {
        std::lock_guard<std::mutex> lock(t.mu);
        if (log_elapsed() >= t.until) t.enabled = false;
        t.pending.swap(t.writing);
        dropped = std::exchange(t.dropped, 0u);
    }
    if (dropped) std::fprintf(t.file, "# dropped %u records\n", dropped);
    const auto bytes = std::fwrite(t.writing.data(), 1, t.writing.size(), t.file);
    if (bytes != t.writing.size() || std::fflush(t.file)) {
        t.enabled = false;
        NXLOG_W("motion", "Trace write failed");
    }
    t.writing.clear();
    if (!t.enabled) {
        std::fclose(t.file);
        t.file = nullptr;
        NXLOG_I("motion", "Capture finished");
    }
}
void stop() {
    trace().enabled = false;
    flush();
}
}  // namespace nxrt::motion
