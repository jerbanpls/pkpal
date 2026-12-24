// SPDX-License-Identifier: GPL-3.0-or-later
// os_android_perfhint.cpp: phone CPU placement (nxrt/perf_hint.h). Android only (the CMake filter on os_android_*.cpp).
// A monitor thread reads every thread's CPU time from /proc/self/task once a second; a thread that used at least kBusyShare of a core
// in that second is busy. Busy threads join the hint session (APerformanceHint_setThreads, API 34; on API 33 the session is made again
// when the set changes). The presenting thread reports each frame's interval against
// the target (1 / the frame cap, set_target_fps): the platform's controller raises the session's clocks and core class until frames meet the target
// and lowers them when they beat it. From API 35 the report carries the CPU and GPU times apart (reportActualWorkDuration2): a GPU-bound frame
// is reported by its CPU time as a share of what the GPU takes, so the platform does not raise CPU clocks for a frame the GPU holds up (before
// API 35 as the one time there is). [sched] phone_power_hint (default on): setPreferPowerEfficiency (API 35) while the phone is warm or the
// frames are GPU-bound. The monitor also keeps threads off the little cores ([sched] fast_cores, big_cores).
// Every APerformanceHint_* and AWorkDuration_* call is looked up at run time because the app's floor is API 30.
#if defined(__ANDROID__)
#include "nxrt/perf_hint.h"

#include <time.h>
#include <dlfcn.h>
#include <sched.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <chrono>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "nxrt/config.h"
#include "nxrt/log.h"
#include "nxrt/thermal.h"
#include "os_thread_times.h"

namespace nxrt::perfhint {
namespace {

constexpr const char* kTag = "perfhint";
constexpr double kBusyShare = 0.05;
constexpr size_t kMaxThreads = 32;

struct Api {
    void* (*get_manager)() = nullptr;
    void* (*create)(void*, const int32_t*, size_t, int64_t) = nullptr;
    int (*report)(void*, int64_t) = nullptr;
    void (*close)(void*) = nullptr;
    int (*set_threads)(void*, const int32_t*, size_t) = nullptr;   // API 34
    // API 35: the work duration with its parts, and the power-efficiency preference
    int (*report2)(void*, void*) = nullptr;
    void* (*work_create)() = nullptr;
    void (*work_set_start)(void*, int64_t) = nullptr;
    void (*work_set_total)(void*, int64_t) = nullptr;
    void (*work_set_cpu)(void*, int64_t) = nullptr;
    void (*work_set_gpu)(void*, int64_t) = nullptr;
    int (*prefer_power)(void*, bool) = nullptr;
    bool has_report2() const { return report2 && work_create && work_set_start && work_set_total && work_set_cpu && work_set_gpu; }
    bool load() {
        get_manager = reinterpret_cast<decltype(get_manager)>(dlsym(RTLD_DEFAULT, "APerformanceHint_getManager"));
        create = reinterpret_cast<decltype(create)>(dlsym(RTLD_DEFAULT, "APerformanceHint_createSession"));
        report = reinterpret_cast<decltype(report)>(dlsym(RTLD_DEFAULT, "APerformanceHint_reportActualWorkDuration"));
        close = reinterpret_cast<decltype(close)>(dlsym(RTLD_DEFAULT, "APerformanceHint_closeSession"));
        set_threads = reinterpret_cast<decltype(set_threads)>(dlsym(RTLD_DEFAULT, "APerformanceHint_setThreads"));
        report2 = reinterpret_cast<decltype(report2)>(dlsym(RTLD_DEFAULT, "APerformanceHint_reportActualWorkDuration2"));
        work_create = reinterpret_cast<decltype(work_create)>(dlsym(RTLD_DEFAULT, "AWorkDuration_create"));
        work_set_start = reinterpret_cast<decltype(work_set_start)>(dlsym(RTLD_DEFAULT, "AWorkDuration_setWorkPeriodStartTimestampNanos"));
        work_set_total = reinterpret_cast<decltype(work_set_total)>(dlsym(RTLD_DEFAULT, "AWorkDuration_setActualTotalDurationNanos"));
        work_set_cpu = reinterpret_cast<decltype(work_set_cpu)>(dlsym(RTLD_DEFAULT, "AWorkDuration_setActualCpuDurationNanos"));
        work_set_gpu = reinterpret_cast<decltype(work_set_gpu)>(dlsym(RTLD_DEFAULT, "AWorkDuration_setActualGpuDurationNanos"));
        prefer_power = reinterpret_cast<decltype(prefer_power)>(dlsym(RTLD_DEFAULT, "APerformanceHint_setPreferPowerEfficiency"));
        return get_manager && create && report && close;
    }
};

Api g_api;
std::atomic<int64_t> g_target_ns{33333333};   // the frame cap's period (30 fps until the cap is first applied): set_target_fps
std::mutex g_mu;            // the session: made and changed by the monitor, reported to by the presenting thread
void* g_session = nullptr;
void* g_work = nullptr;                          // the AWorkDuration reused for every report (made on the first one, kept)
bool g_report2_off = false;                      // reportActualWorkDuration2 failed repeatedly: the plain report from now on
int g_report2_fails = 0;
std::atomic<uint64_t> g_gpu_ns{0};               // note_gpu_frame_us
std::atomic<float> g_gpu_bound{0.f};             // share of the latest frames that were GPU-bound (exponential, 0.05 a frame)
std::atomic<bool> g_report2_logged{false};

// CPU time (ns) of every thread of this process.
std::unordered_map<int32_t, uint64_t> cpu_times(const std::vector<os::ThreadTimes>& threads) {
    std::unordered_map<int32_t, uint64_t> out;
    for (const os::ThreadTimes& t : threads) out[t.tid] = t.cpu_ns;
    return out;
}

// [sched] fast_cores: which threads stay off the little cores.
enum class FastCores {
    Auto,   // all of them, on a phone with at least six faster cores
    On,     // those that do a frame's work, however many faster cores there are; background work keeps every core
    All,    // all of them, however many faster cores there are
    Off,
};

FastCores fast_cores() {
    const std::string v = config_get_str("sched", "fast_cores", "auto");
    if (v == "on") return FastCores::On;
    if (v == "all") return FastCores::All;
    if (v == "off") return FastCores::Off;
    if (v != "auto") NXLOG_W(kTag, "[sched] fast_cores = %s is not auto, on, all or off: auto", v.c_str());
    return FastCores::Auto;
}

// Threads no frame waits for (names of log_set_thread_name): shader and pipeline builds, cache files, logs and watchdogs.
bool background(const char* name) {
    static constexpr const char* kNames[] = {"nvn-gpl",  "nvn-async-pipe", "nvn-prewarm", "nvn-cache-save", "nvn-pack-", "nvn-pool-stock", "nvn-shader-",
                                             "memguard", "mem-giveback",   "hitch",       "watchdog",       "soak",      "starve-guard",   "audio-stats"};
    return std::any_of(std::begin(kNames), std::end(kNames), [name](const char* n) { return std::strncmp(name, n, std::strlen(n)) == 0; });
}

// The cores that are not little ones (under 70 % of the fastest core's capacity). False, and the threads are left alone, when the kernel does
// not say, when no core is little, or when `mode` is Auto and fewer than six would be left for the game's, the driver's and the system's threads.
bool big_cores(cpu_set_t& out, FastCores mode) {
    const long n = std::min<long>(sysconf(_SC_NPROCESSORS_CONF), CPU_SETSIZE);
    for (const char* leaf : {"cpu_capacity", "cpufreq/cpuinfo_max_freq"}) {
        std::vector<long> cap;
        for (long i = 0; i < n; ++i) {
            char p[96];
            snprintf(p, sizeof p, "/sys/devices/system/cpu/cpu%ld/%s", i, leaf);
            FILE* f = fopen(p, "r");
            if (!f) break;
            long v = 0;
            if (fscanf(f, "%ld", &v) == 1 && v > 0) cap.push_back(v);
            fclose(f);
        }
        if (cap.empty() || cap.size() != static_cast<size_t>(n)) continue;
        const long top = *std::max_element(cap.begin(), cap.end());
        std::string text;
        CPU_ZERO(&out);
        for (long i = 0; i < n; ++i) {
            if (cap[i] * 10 >= top * 7) CPU_SET(i, &out);
            text += " " + std::to_string(cap[i]);
        }
        const bool use = CPU_COUNT(&out) >= (mode == FastCores::Auto ? 6 : 1) && CPU_COUNT(&out) < n;
        NXLOG_I(kTag, "cores by %s:%s; %d of %ld are not little: %s", leaf, text.c_str(), CPU_COUNT(&out), n, !use ? "every core is used" : mode == FastCores::On ? "the threads a frame waits for stay on those" : "the threads stay on those");
        return use;
    }
    NXLOG_I(kTag, "cores: the kernel gives no capacities, every core is used");
    return false;
}

void monitor() {
    if (!config_get_bool("sched", "phone_hint", true)) {
        NXLOG_I(kTag, "hint session off ([sched] phone_hint = false)");
        return;
    }
    void* const mgr = g_api.load() ? g_api.get_manager() : nullptr;
    const bool power_hint = config_get_bool("sched", "phone_power_hint", true);
    NXLOG_I(kTag, "hint session %s (setThreads %s, separate CPU and GPU times %s, power efficiency %s)", mgr ? "on" : "not on this Android version",
            g_api.set_threads ? "yes" : "no", g_api.has_report2() ? "yes" : "no (API 35)",
            !g_api.prefer_power ? "not on this Android version (API 35)" : power_hint ? "on" : "off ([sched] phone_power_hint = false)");
    if (!mgr) return;
    if (g_api.prefer_power && power_hint) nxrt::thermal::headroom_start();   // the status the preference follows (one poller, shared)
    bool efficient = false;   // the preference last sent to the session
    std::unordered_map<int32_t, uint64_t> last = cpu_times(os::thread_times());
    std::vector<int32_t> in_session;
    cpu_set_t big;
    const FastCores mode = fast_cores();
    const bool place = mode != FastCores::Off && big_cores(big, mode);
    bool place_failed = false;
    int64_t session_target = 0;
    for (;;) {
        std::this_thread::sleep_for(std::chrono::seconds(1));
        const std::vector<os::ThreadTimes> threads = os::thread_times();
        std::vector<int32_t> busy;
        for (const os::ThreadTimes& t : threads) {
            const int32_t tid = t.tid;
            const auto it = last.find(tid);
            // every second: Android resets the mask when the app goes to the background or comes back, and a new thread may have an old one
            if (place && !(mode == FastCores::On && background(t.name)) && sched_setaffinity(tid, sizeof big, &big) != 0 && errno != ESRCH && !place_failed) {
                place_failed = true;
                NXLOG_W(kTag, "a thread could not be kept off the little cores (errno %d; logged once)", errno);
            }
            if (it != last.end() && t.cpu_ns > it->second && static_cast<double>(t.cpu_ns - it->second) >= kBusyShare * 1e9) busy.push_back(tid);
        }
        last = cpu_times(threads);
        std::sort(busy.begin(), busy.end());
        if (busy.size() > kMaxThreads) busy.resize(kMaxThreads);

        std::lock_guard<std::mutex> lk(g_mu);
        const int64_t target = g_target_ns.load(std::memory_order_relaxed);
        // the frame cap changed (60 fps pick, a refresh-rate pace): a session keeps the target it was made with, so make it again
        if (g_session && target != session_target) { g_api.close(g_session); g_session = nullptr; in_session.clear(); }
        if (busy.empty()) {
            if (g_session) { g_api.close(g_session); g_session = nullptr; in_session.clear(); }
            continue;
        }
        if (!g_session || busy != in_session) {
            if (g_session && g_api.set_threads && g_api.set_threads(g_session, busy.data(), busy.size()) == 0) {
                in_session = busy;
            } else {
                if (g_session) g_api.close(g_session);
                g_session = g_api.create(mgr, busy.data(), busy.size(), target);
                session_target = target;
                in_session = g_session ? busy : std::vector<int32_t>{};
                efficient = false;   // a new session starts with the default
                if (!g_session) NXLOG_W(kTag, "APerformanceHint_createSession failed for %zu threads", busy.size());
            }
        }
        // B2: prefer power efficiency while the phone is warm (thermal status light or worse) or the frames are GPU-bound (a hysteresis: on at
        // 60 % of the latest frames, off under 40 %)
        if (g_session && g_api.prefer_power && power_hint) {
            nxrt::thermal::Headroom h;
            nxrt::thermal::headroom(&h);
            const float bound = g_gpu_bound.load(std::memory_order_relaxed);
            const bool warm = h.status >= 1, gpu = bound > (efficient ? 0.4f : 0.6f);
            const bool want = warm || gpu;
            if (want != efficient && g_api.prefer_power(g_session, want) == 0) {
                efficient = want;
                NXLOG_I(kTag, "power efficiency %s (thermal status %d, %.0f %% of the latest frames GPU-bound)", want ? "preferred" : "not preferred", h.status,
                        static_cast<double>(bound) * 100.0);
            }
        }
    }
}

}  // namespace

void set_target_fps(double fps) {
    const double f = std::clamp(fps > 0 ? fps : 60.0, 10.0, 240.0);
    g_target_ns.store(static_cast<int64_t>(1e9 / f), std::memory_order_relaxed);
}

void note_gpu_frame_us(uint32_t us) { g_gpu_ns.store(static_cast<uint64_t>(us) * 1000ull, std::memory_order_relaxed); }
uint64_t gpu_frame_ns() { return g_gpu_ns.load(std::memory_order_relaxed); }

void frame(uint64_t interval_ns, const FrameWork& work) {
    static std::once_flag once;
    std::call_once(once, [] { std::thread(monitor).detach(); });
    if (interval_ns == 0 || interval_ns > 250000000ull) return;   // the first frame, or a hitch: no frame rate
    g_gpu_bound.store(g_gpu_bound.load(std::memory_order_relaxed) * 0.95f + (work.gpu_bound ? 0.05f : 0.f), std::memory_order_relaxed);
    std::unique_lock<std::mutex> lk(g_mu, std::try_to_lock);
    if (!lk.owns_lock() || !g_session) return;
    // The CPU of a frame the GPU holds up only has to be done when the GPU is, so its time is reported as a share of the longer of the target
    // and the GPU's time: raising CPU clocks for the wait on the GPU takes the GPU's share of the phone's power and makes the frame longer.
    const int64_t interval = static_cast<int64_t>(interval_ns), cpu = std::min(static_cast<int64_t>(work.cpu_ns), interval);
    const int64_t target = g_target_ns.load(std::memory_order_relaxed), limit = std::max(target, static_cast<int64_t>(work.gpu_ns));
    const int64_t total = work.gpu_bound && cpu > 0 ? std::max<int64_t>(1, cpu * (target / 1000) / (limit / 1000)) : interval;
    // the parts apart (API 35); older, or refused: the one time
    if (g_api.has_report2() && !g_report2_off && (work.cpu_ns > 0 || work.gpu_ns > 0)) {
        if (!g_work) g_work = g_api.work_create();
        timespec ts{};
        clock_gettime(CLOCK_MONOTONIC, &ts);
        const int64_t now = static_cast<int64_t>(ts.tv_sec) * 1000000000ll + ts.tv_nsec;
        if (g_work && now > interval) {
            g_api.work_set_start(g_work, now - interval);
            g_api.work_set_total(g_work, total);
            g_api.work_set_cpu(g_work, std::max<int64_t>(1, std::min(cpu, total)));
            g_api.work_set_gpu(g_work, static_cast<int64_t>(work.gpu_ns));
            if (g_api.report2(g_session, g_work) == 0) {
                g_report2_fails = 0;
                if (!g_report2_logged.exchange(true)) NXLOG_I(kTag, "hint session: reporting CPU and GPU times apart (reportActualWorkDuration2)");
                return;
            }
            if (++g_report2_fails >= 30) {
                g_report2_off = true;
                NXLOG_W(kTag, "reportActualWorkDuration2 refused 30 reports in a row: one time a frame is reported instead");
            }
        }
    }
    g_api.report(g_session, total);
}

}  // namespace nxrt::perfhint
#endif  // __ANDROID__
