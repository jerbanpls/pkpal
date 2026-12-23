// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
// The memory guard (nxrt/memguard.h): measures, keeps the last value for the overlay, and ends the game with a report at the limit.
#include "nxrt/memguard.h"

#include <windows.h>
#include <psapi.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <future>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "nxrt/config.h"
#include "nxrt/diag.h"
#include "nxrt/game.h"
#include "nxrt/gauge.h"
#include "nxrt/log.h"

namespace nxrt {
namespace {

using Clock = std::chrono::steady_clock;

constexpr const char* kTag = "memory";
constexpr double kGiB = 1024.0 * 1024.0 * 1024.0;
constexpr double kFallbackLimitGb = 8.0;
constexpr std::chrono::milliseconds kDefaultInterval{250};
constexpr uint64_t kNoReading = UINT64_MAX;
constexpr UINT kExitCode = 3;
constexpr std::chrono::seconds kLogPeriod{30};
constexpr std::chrono::seconds kGaugeDeadline{3};

double gb(uint64_t bytes) { return static_cast<double>(bytes) / kGiB; }

std::atomic<uint64_t (*)()> g_discount{nullptr};
std::atomic<uint64_t> g_now{kNoReading}, g_peak{0};   // the peak is stored first: a reader of g_now finds a peak that includes it

struct Guard {
    std::mutex control;   // serialises start and stop
    std::mutex m;         // guards `stop`
    std::condition_variable wake;
    bool stop = false;
    std::thread thread;
};

// Never destroyed: the thread may still run when the program's statics go.
Guard& guard() {
    static Guard* const g = new Guard;
    return *g;
}

uint64_t without_discount(uint64_t footprint) {
    const auto discount = g_discount.load();
    return footprint - std::min(footprint, discount ? discount() : 0);
}

// What a run of the guard goes by: the options, and the settings for what they leave open.
struct Rules {
    uint64_t limit;
    std::chrono::milliseconds interval;
    decltype(MemGuardOptions::on_exceed) on_exceed;
    void* user;

    explicit Rules(const MemGuardOptions& o) : limit(o.limit_bytes), interval(o.poll_ms), on_exceed(o.on_exceed), user(o.user) {
        if (!limit) {
            const double bytes = kGiB * (config_has("memory", "limit_gb") ? memguard_limit_gb(config_get_str("memory", "limit_gb").c_str())
                                                                          : platform_limit_gb());
            limit = bytes < 0x1p64 ? static_cast<uint64_t>(bytes) : UINT64_MAX;
        }
        if (interval.count() == 0) {
            const int64_t ms = config_get_int("memory", "poll_ms");
            interval = ms > 0 ? std::chrono::milliseconds(std::min<int64_t>(ms, UINT32_MAX)) : kDefaultInterval;
        }
    }

private:
    static double platform_limit_gb() { return game::info().platform == game::Platform::Switch2 ? 16 : kFallbackLimitGb; }
};

// The report: every line goes to the log, the report file and the standard error output at once.
class Report {
public:
    Report() {
        if (const std::string path = crash_report_path(); !path.empty()) file_ = std::fopen(path.c_str(), "wb");
    }
    ~Report() {
        flush();
        if (file_) std::fclose(file_);
    }
    Report(const Report&) = delete;
    Report& operator=(const Report&) = delete;

    __attribute__((format(printf, 2, 3))) void line(const char* format, ...) {
        char text[512];
        va_list args;
        va_start(args, format);
        std::vsnprintf(text, sizeof text, format, args);
        va_end(args);
        NXLOG_E(kTag, "%s", text);
        for (std::FILE* f : {file_, stderr})
            if (f) std::fprintf(f, "%s\n", text);
    }
    void flush() {
        log_flush();
        for (std::FILE* f : {file_, stderr})
            if (f) std::fflush(f);
    }

private:
    std::FILE* file_ = nullptr;
};

// Reading a gauge can need a lock that a stuck thread holds: a thread of its own reads them, and is left behind when it does not answer.
void report_gauges(Report& r) {
    std::packaged_task<std::vector<std::pair<std::string, int64_t>>()> read(gauge_read_all);
    auto gauges = read.get_future();
    std::thread(std::move(read)).detach();
    r.line("gauges:");
    if (gauges.wait_for(kGaugeDeadline) == std::future_status::ready) {
        for (const auto& [name, value] : gauges.get()) r.line("  %s = %lld", name.c_str(), static_cast<long long>(value));
    } else {
        r.line("  no answer within %d s: a stuck thread holds a lock they need", static_cast<int>(kGaugeDeadline.count()));
    }
}

void stop_game(uint64_t value, uint64_t footprint, uint64_t limit) {
    {
        Report r;
        r.line("MEMORY LIMIT: the game was stopped because its memory passed the memory limit ([memory] limit_gb)");
        r.line("  in use %.2f GB, limit %.2f GB, peak %.2f GB", gb(value), gb(limit), gb(g_peak.load()));
        r.line("  private memory %.2f GB, of it %.2f GB subtracted as video memory", gb(footprint), gb(footprint - value));
        PROCESS_MEMORY_COUNTERS counters{};
        counters.cb = sizeof counters;
        if (GetProcessMemoryInfo(GetCurrentProcess(), &counters, sizeof counters))
            r.line("  working set %.2f GB, peak %.2f GB", gb(counters.WorkingSetSize), gb(counters.PeakWorkingSetSize));
        r.line("  frames shown: %llu", static_cast<unsigned long long>(diag_frame_count()));
        std::istringstream frame_times(frame_times_summary(30));
        for (std::string text; std::getline(frame_times, text);) r.line("%s", text.c_str());
        r.flush();   // the gauges may never answer
        report_gauges(r);
    }
    TerminateProcess(GetCurrentProcess(), kExitCode);
}

void run(const Rules rules) {
    log_set_thread_name("memguard");
    Guard& g = guard();
    const double warn_at = 0.75 * static_cast<double>(rules.limit);
    bool warned = false, acted = false;
    auto next_log = Clock::now() + kLogPeriod;
    for (;;) {
        {
            std::unique_lock lk(g.m);
            if (g.wake.wait_for(lk, rules.interval, [&g] { return g.stop; })) return;
        }
        const uint64_t footprint = memguard_footprint();
        if (!footprint) continue;   // the query failed
        const uint64_t value = without_discount(footprint);
        const uint64_t peak = std::max(g_peak.load(std::memory_order_relaxed), value);
        g_peak.store(peak, std::memory_order_relaxed);
        g_now.store(value, std::memory_order_release);

        if (const auto now = Clock::now(); now >= next_log) {
            next_log = now + kLogPeriod;
            NXLOG_I(kTag, "footprint %.2f GB, peak %.2f GB, limit %.2f GB", gb(value), gb(peak), gb(rules.limit));
        }
        if (!warned && static_cast<double>(value) > warn_at) {
            warned = true;
            NXLOG_W(kTag, "footprint %.2f GB is over 75%% of the memory limit: the game will be stopped at %.2f GB", gb(value), gb(rules.limit));
        }
        if (!acted && value > rules.limit) {
            acted = true;
            if (rules.on_exceed) rules.on_exceed(value, rules.limit, rules.user);
            else stop_game(value, footprint, rules.limit);
        }
    }
}

}  // namespace

uint64_t memguard_footprint() {
    PROCESS_MEMORY_COUNTERS_EX counters{};
    counters.cb = sizeof counters;
    if (!GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&counters), sizeof counters)) return 0;
    return counters.PrivateUsage;
}

void memguard_set_discount(uint64_t (*gpu_bytes)()) { g_discount.store(gpu_bytes); }

uint64_t memguard_footprint_host() { return without_discount(memguard_footprint()); }

bool memguard_reading(uint64_t* footprint, uint64_t* peak) {
    const uint64_t now = g_now.load(std::memory_order_acquire);
    if (now == kNoReading) return false;
    *footprint = now;
    *peak = std::max(now, g_peak.load(std::memory_order_relaxed));   // a restart between the two reads begins a new peak
    return true;
}

double memguard_limit_gb(const char* env_text) {
    const double v = env_text ? std::strtod(env_text, nullptr) : 0;
    return std::isfinite(v) && v > 0 ? v : kFallbackLimitGb;
}

void memguard_start(const MemGuardOptions& opt) {
    Guard& g = guard();
    std::lock_guard control(g.control);
    if (g.thread.joinable()) return;
    g_peak.store(0, std::memory_order_relaxed);
    g.stop = false;   // no thread runs
    g.thread = std::thread(run, Rules(opt));
}

void memguard_stop() {
    Guard& g = guard();
    std::lock_guard control(g.control);
    if (!g.thread.joinable()) return;
    {
        std::lock_guard lk(g.m);
        g.stop = true;
    }
    g.wake.notify_all();
    g.thread.join();
    g_now.store(kNoReading);
}

}  // namespace nxrt
