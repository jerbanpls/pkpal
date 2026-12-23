// SPDX-License-Identifier: GPL-3.0-or-later
// Pool residency detector (nvn_pool_residency_detect.h). Its state lives in [nvn] pool_residency_state (default pool_residency.state, next
// to the pipeline cache): key=value lines, rewritten after each in-world period and at the end of the session.
//
// The evidence reads what the runtime counts anyway: the performance report's 10 s periods (perf_report.h set_period_listener: free frames,
// their mean rate, mean GPU busy time, GPU-bound verdict) on the hitch monitor's thread, and the copies' bind counters and hot pages
// (detect_note_pool, render thread, with their summary line). A period counts when it had free frames and no loading submission.
//
// "Too slow" is the mean GPU busy time per free frame (kSlowGpuMs), not a frame rate: the free frames' median misses the slow ones (#693
// follow-up: an RTX 2060 whose player saw 42 fps read a median of 68 fps, its frames at the game's 60 fps ceiling counted as capped).
// The self-check compares the mean frame time (what the player sees), so a residency that only moves the cost to the CPU is turned off.
//
// The state's sums add up across sessions (players stop after a minute or two). selfcheck_pending is 1 while a self-check session runs;
// the session end (perf::set_session_end_listener) sets it back to 0, so a 1 found at start means the last one died (a crash, a device
// loss the process did not survive): verdict off.
#include "nvn_pool_residency_detect.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <mutex>
#include <utility>
#include <vector>

#include "nxrt/config.h"
#include "nxrt/log.h"
#include "nxrt/perf_report.h"
#include "nxrt/platform_facts.h"

namespace nxrt::nvn::be::gpu::pool_detail {
namespace {

constexpr const char* kTag = "nvn.pool";
constexpr int kStateVersion = 2;                   // version 1 (log-only builds): its verdicts used a frame-rate rule and are not applied
constexpr int kRev = 1;                            // detector revision: a failed self-check of an older one is forgotten (judged again)
constexpr uint64_t kMaxVram = 8ull << 30;          // cards of 8 GB report a little under 8 GiB
constexpr double kWorldSeconds = 180.0;            // in-world time before a verdict (and a self-check result), across sessions
constexpr double kGpuBoundShare = 0.5;
constexpr double kSlowGpuMs = 15.0;                // GPU busy per frame at which 60 fps (16.7 ms) cannot hold once the CPU side is added
constexpr double kHostShare = 0.10;                // pool reads over all reads the copies could serve
constexpr uint64_t kHotBytes = 16ull << 20;        // hot pages left in host memory
constexpr double kMinGain = 0.95;                  // self-check: mean frame time at most this share of the baseline

enum class Phase { Off, Collect, Check };

struct Sums {      // in-world periods, across sessions
    double world_s = 0, gpu_s = 0;
    double frame_ms_sum = 0, gpu_ms_sum = 0;       // per free frame, summed (mean = sum / frames)
    double frames = 0, gpu_frames = 0;
    int64_t copy = 0, pool = 0;
    uint64_t hot_max = 0, cap_events = 0;
};

struct Detector {
    std::atomic<bool> active{false};
    std::atomic<uint64_t> world_subs{0}, loading_subs{0};
    std::atomic<int64_t> copy_binds{0}, pool_binds{0};
    std::atomic<uint64_t> hot{0}, released{0};
    std::atomic<bool> starved{false};
    // hitch monitor's thread (and start / session end), under mu
    std::mutex mu;
    DetectHw hw;
    std::string state_path;
    Phase phase = Phase::Off;
    uint64_t last_world = 0, last_loading = 0, last_released = 0;
    int64_t last_copy = 0, last_pool = 0;
    Sums sums;                     // Collect: the evidence; Check: the self-check's sessions
    std::string verdict, why;      // as in the file
    std::string selfcheck = "none";   // none | running | passed | failed
    double baseline_frame_ms = 0, baseline_gpu_ms = 0;
    bool pending = false;
    std::string fallback;          // detect_note_fallback's reason
    bool ended = false;
};
Detector g_d;

using StateMap = std::vector<std::pair<std::string, std::string>>;

StateMap read_state(const std::string& path) {
    StateMap s;
    std::ifstream f(path, std::ios::binary);
    for (std::string line; f && std::getline(f, line);) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const size_t eq = line.find('=');
        if (line.empty() || line[0] == '#' || eq == std::string::npos) continue;
        s.push_back({line.substr(0, eq), line.substr(eq + 1)});
    }
    return s;
}

std::string sget(const StateMap& s, const char* key) {
    for (const auto& [k, v] : s)
        if (k == key) return v;
    return "";
}
double dget(const StateMap& s, const char* key) { return std::atof(sget(s, key).c_str()); }

double mean_frame(const Sums& s) { return s.frames > 0 ? s.frame_ms_sum / s.frames : 0.0; }
double mean_gpu(const Sums& s) { return s.gpu_frames > 0 ? s.gpu_ms_sum / s.gpu_frames : 0.0; }
double host_share(const Sums& s) { return s.copy + s.pool ? static_cast<double>(s.pool) / static_cast<double>(s.copy + s.pool) : 0.0; }

// caller holds mu
void write_state() {
    Detector& d = g_d;
    std::ofstream f(d.state_path, std::ios::binary | std::ios::trunc);
    if (!f) {
        NXLOG_W(kTag, "pool residency detector: cannot write %s", d.state_path.c_str());
        return;
    }
    const Sums& s = d.sums;
    char b[1536];
    std::snprintf(b, sizeof b,
                  "# pool residency detector ([nvn] pool_residency = auto applies verdict=on at the next start; delete this file to judge again)\n"
                  "version=%d\nrev=%d\ngpu=%s\nvram_mib=%llu\nverdict=%s\nwhy=%s\nselfcheck=%s\nselfcheck_pending=%d\nbaseline_frame_ms=%.3f\nbaseline_gpu_ms=%.3f\n"
                  "phase=%s\nworld_s=%.1f\ngpu_s=%.1f\nframe_ms_sum=%.3f\nframes=%.0f\ngpu_ms_sum=%.3f\ngpu_frames=%.0f\ncopy_binds=%lld\npool_binds=%lld\n"
                  "hot_max_mib=%llu\ncap_events=%llu\n",
                  kStateVersion, kRev, d.hw.gpu.c_str(), static_cast<unsigned long long>(d.hw.vram >> 20), d.verdict.c_str(), d.why.c_str(),
                  d.selfcheck.c_str(), d.pending ? 1 : 0, d.baseline_frame_ms, d.baseline_gpu_ms, d.phase == Phase::Check ? "check" : "collect", s.world_s,
                  s.gpu_s, s.frame_ms_sum, s.frames, s.gpu_ms_sum, s.gpu_frames, static_cast<long long>(s.copy), static_cast<long long>(s.pool),
                  static_cast<unsigned long long>(s.hot_max >> 20), static_cast<unsigned long long>(s.cap_events));
    f << b;
}

Sums read_sums(const StateMap& st) {
    Sums s;
    s.world_s = dget(st, "world_s");
    s.gpu_s = dget(st, "gpu_s");
    s.frame_ms_sum = dget(st, "frame_ms_sum");
    s.frames = dget(st, "frames");
    s.gpu_ms_sum = dget(st, "gpu_ms_sum");
    s.gpu_frames = dget(st, "gpu_frames");
    s.copy = std::atoll(sget(st, "copy_binds").c_str());
    s.pool = std::atoll(sget(st, "pool_binds").c_str());
    s.hot_max = static_cast<uint64_t>(std::atoll(sget(st, "hot_max_mib").c_str())) << 20;
    s.cap_events = static_cast<uint64_t>(std::atoll(sget(st, "cap_events").c_str()));
    return s;
}

// caller holds mu: the self-check's end (passed / failed), written and logged
void check_done(bool passed, const std::string& why) {
    Detector& d = g_d;
    d.selfcheck = passed ? "passed" : "failed";
    d.verdict = passed ? "on" : "off";
    d.why = why;
    d.phase = Phase::Off;
    d.pending = false;
    write_state();
    d.active.store(false, std::memory_order_relaxed);
    if (passed)
        NXLOG_I(kTag, "pool residency detector: self-check passed: %s; auto keeps the residency on from the next start", why.c_str());
    else
        NXLOG_W(kTag, "pool residency detector: self-check failed: %s; auto turns the residency off from the next start, remembered in %s", why.c_str(),
                d.state_path.c_str());
}

void on_period(const perf::Period& p) {
    Detector& d = g_d;
    if (!d.active.load(std::memory_order_relaxed)) return;
    std::lock_guard<std::mutex> lk(d.mu);
    if (d.phase == Phase::Off) return;
    const uint64_t w = d.world_subs.load(std::memory_order_relaxed), l = d.loading_subs.load(std::memory_order_relaxed);
    const uint64_t dw = w - d.last_world, dl = l - d.last_loading;
    d.last_world = w;
    d.last_loading = l;
    const int64_t c = d.copy_binds.load(std::memory_order_relaxed), h = d.pool_binds.load(std::memory_order_relaxed);
    const int64_t dc = std::max<int64_t>(0, c - d.last_copy), dh = std::max<int64_t>(0, h - d.last_pool);
    d.last_copy = c;
    d.last_pool = h;
    const uint64_t rel = d.released.load(std::memory_order_relaxed);
    const uint64_t drel = rel - d.last_released;
    d.last_released = rel;
    const uint64_t hot = d.hot.load(std::memory_order_relaxed);
    const bool starved = d.starved.load(std::memory_order_relaxed);
    const bool world = p.free && dw && !dl;
    const double frame_ms = p.fps > 0 ? 1000.0 / p.fps : 0.0;       // the free frames' mean
    const double share = dc + dh ? static_cast<double>(dh) / static_cast<double>(dc + dh) : 0.0;
    Sums& s = d.sums;
    if (world) {
        const double n = static_cast<double>(p.free);
        s.world_s += p.seconds;
        if (p.gpu_bound) s.gpu_s += p.seconds;
        s.frame_ms_sum += frame_ms * n;
        s.frames += n;
        if (p.gpu_ms >= 0) {
            s.gpu_ms_sum += p.gpu_ms * n;
            s.gpu_frames += n;
        }
        s.copy += dc;
        s.pool += dh;
        s.hot_max = std::max(s.hot_max, hot);
        if (drel || starved) ++s.cap_events;
    }
    char gpu_txt[32];
    if (p.gpu_ms >= 0) std::snprintf(gpu_txt, sizeof gpu_txt, "%.1f ms", p.gpu_ms);
    else std::snprintf(gpu_txt, sizeof gpu_txt, "n/a");
    const char* kind = world ? "in-world" : (dl ? "loading" : (!p.free ? "no free frames" : "not in-world"));
    if (d.phase == Phase::Check) {
        NXLOG_I(kTag, "pool residency detector: self-check period %.1f s %s (%llu free frames, mean %.1f ms, GPU %s); so far in-world %.0f of %.0f s, mean frame %.2f ms "
                "(baseline %.2f ms, needs %.2f or less), GPU busy %.2f ms (baseline %.2f ms)",
                p.seconds, kind, static_cast<unsigned long long>(p.free), frame_ms, gpu_txt, s.world_s, kWorldSeconds, mean_frame(s), d.baseline_frame_ms,
                d.baseline_frame_ms * kMinGain, mean_gpu(s), d.baseline_gpu_ms);
        if (!d.fallback.empty()) {
            check_done(false, "the residency fell back: " + d.fallback);
            return;
        }
        if (s.world_s >= kWorldSeconds && s.frames > 0) {
            char why[256];
            const bool gain = mean_frame(s) <= d.baseline_frame_ms * kMinGain;
            std::snprintf(why, sizeof why, "mean frame %.2f ms against %.2f ms without it (GPU busy %.2f against %.2f ms)%s", mean_frame(s), d.baseline_frame_ms,
                          mean_gpu(s), d.baseline_gpu_ms, gain ? "" : ": not 5% faster");
            check_done(gain, why);
            return;
        }
        write_state();     // the sums so far (a later session goes on from them)
        return;
    }
    // Phase::Collect
    std::string verdict = "collecting", why;
    if (s.world_s >= kWorldSeconds) {
        const double gpu_share = s.gpu_s / s.world_s;
        const bool host_heavy = host_share(s) >= kHostShare || s.hot_max >= kHotBytes || s.cap_events > 0;
        if (gpu_share < kGpuBoundShare) { verdict = "off"; why = "not GPU-bound most of the time"; }
        else if (s.gpu_frames <= 0 || mean_gpu(s) < kSlowGpuMs) { verdict = "off"; why = "the GPU keeps up with 60 fps"; }
        else if (!host_heavy) { verdict = "off"; why = "the draws read little from host memory"; }
        else { verdict = "on"; why = "GPU-bound, too slow for 60 fps, and the draws read host memory"; }
    }
    NXLOG_I(kTag, "pool residency detector: period %.1f s %s (%llu free frames, mean %.1f ms, GPU %s, %s; pool reads %.1f%% of %lld, hot %llu KiB, cap events "
            "%llu%s); so far in-world %.0f of %.0f s, GPU-bound %.0f%%, mean frame %.1f ms, GPU busy %.1f ms (slow at %.1f), pool reads %.1f%%, hot at most %llu MiB, "
            "cap events %llu -> %s%s%s",
            p.seconds, kind, static_cast<unsigned long long>(p.free), frame_ms, gpu_txt, p.gpu_bound ? "GPU-bound" : "not GPU-bound", share * 100.0,
            static_cast<long long>(dc + dh), static_cast<unsigned long long>(hot >> 10), static_cast<unsigned long long>(drel), starved ? ", cap used up" : "",
            s.world_s, kWorldSeconds, s.world_s > 0 ? s.gpu_s / s.world_s * 100.0 : 0.0, mean_frame(s), mean_gpu(s), kSlowGpuMs, host_share(s) * 100.0,
            static_cast<unsigned long long>(s.hot_max >> 20), static_cast<unsigned long long>(s.cap_events),
            verdict == "on" ? "on from the next start" : verdict == "off" ? "stays off" : "collecting", why.empty() ? "" : ": ", why.c_str());
    if (verdict == "collecting") {
        write_state();
        return;
    }
    d.verdict = verdict;
    d.why = why;
    d.baseline_frame_ms = mean_frame(s);
    d.baseline_gpu_ms = mean_gpu(s);
    d.selfcheck = "none";
    d.phase = Phase::Off;
    write_state();
    d.active.store(false, std::memory_order_relaxed);
    NXLOG_I(kTag, "pool residency detector: verdict '%s' (%s) written to %s; baseline mean frame %.2f ms, GPU busy %.2f ms", verdict.c_str(), why.c_str(),
            d.state_path.c_str(), d.baseline_frame_ms, d.baseline_gpu_ms);
}

void on_session_end() {
    Detector& d = g_d;
    std::lock_guard<std::mutex> lk(d.mu);
    if (d.ended || d.state_path.empty()) return;
    d.ended = true;
    if (d.phase == Phase::Check && !d.fallback.empty()) {
        check_done(false, "the residency fell back: " + d.fallback);
        return;
    }
    if (!d.pending && d.phase == Phase::Off) return;
    d.pending = false;
    write_state();
    NXLOG_I(kTag, "pool residency detector: session end: %s so far %.0f of %.0f s in-world (state kept in %s)", d.phase == Phase::Check ? "self-check" : "evidence",
            d.sums.world_s, kWorldSeconds, d.state_path.c_str());
}

// The hardware gate: empty when it passes, else why not.
std::string hw_gate(const DetectHw& hw) {
    if constexpr (facts::kPhone) return "a phone";
#if defined(__APPLE__)
    return "a Mac (unified memory)";
#endif
    if (!hw.discrete) return "not a discrete GPU";
    if (hw.rebar) return "resizable BAR is on";
    if (hw.vram > kMaxVram) return "over 8 GiB of video memory";
    if (!hw.sparse) return "no sparse buffers (or [nvn] mirror_sparse = off)";
    if (!hw.copies_on) return "the device-local copies are off";
    if (hw.split) return "[nvn] gpu_split is on";
    return "";
}

void arm() {
    g_d.active.store(true, std::memory_order_release);
    perf::set_period_listener(on_period);
    perf::set_session_end_listener(on_session_end);
}

}  // namespace

DetectPlan detect_start(const DetectHw& hw, const std::string& setting) {
    DetectPlan plan;
    if (setting != "auto") {
        NXLOG_I(kTag, "pool residency detector: skipped ([nvn] pool_residency = %s: the player's setting wins)", setting.c_str());
        plan.why = "the player's setting";
        return plan;
    }
    const std::string no = hw_gate(hw);
    if (!no.empty()) {
        NXLOG_I(kTag, "pool residency detector: not eligible: %s", no.c_str());
        plan.why = "not eligible (" + no + ")";
        return plan;
    }
    Detector& d = g_d;
    std::lock_guard<std::mutex> lk(d.mu);
    d.hw = hw;
    d.state_path = config_get_str("nvn", "pool_residency_state", "pool_residency.state");
    const StateMap st = read_state(d.state_path);
    const int version = std::atoi(sget(st, "version").c_str());
    const int rev = std::atoi(sget(st, "rev").c_str());
    d.verdict = version == kStateVersion ? sget(st, "verdict") : "";
    d.why = sget(st, "why");
    d.selfcheck = version == kStateVersion && !sget(st, "selfcheck").empty() ? sget(st, "selfcheck") : "none";
    d.baseline_frame_ms = dget(st, "baseline_frame_ms");
    d.baseline_gpu_ms = dget(st, "baseline_gpu_ms");
    const bool was_pending = sget(st, "selfcheck_pending") == "1";
    if (version && version != kStateVersion)
        NXLOG_I(kTag, "pool residency detector: %s is from an older detector (version %d): judged again from nothing", d.state_path.c_str(), version);
    if (d.selfcheck == "failed" && rev < kRev) {
        NXLOG_I(kTag, "pool residency detector: the failed self-check in %s was made by detector revision %d (now %d): judged again from nothing",
                d.state_path.c_str(), rev, kRev);
        d.verdict.clear();
        d.selfcheck = "none";
    }
    // a self-check session that never reached its end: the process died with the residency running
    if (d.verdict == "on" && d.selfcheck != "passed" && was_pending) {
        d.phase = Phase::Off;
        d.sums = read_sums(st);
        check_done(false, "the last session with the residency ended without the game's closing line (a crash, or a device loss it did not survive)");
        plan.why = "the detector's self-check failed (" + d.why + ")";
        return plan;
    }
    if (d.verdict == "on" && d.selfcheck == "passed") {
        NXLOG_I(kTag, "pool residency detector: verdict on, self-check passed (%s): the residency runs; nothing more is measured", d.why.c_str());
        plan.apply = true;
        plan.why = "the detector's verdict in " + d.state_path + " (self-check passed)";
        return plan;
    }
    if (d.verdict == "on") {     // self-check: this session (and the next ones, until 3 minutes in-world) runs the residency and measures it
        d.phase = Phase::Check;
        d.sums = sget(st, "phase") == "check" ? read_sums(st) : Sums{};
        d.selfcheck = "running";
        d.pending = true;
        write_state();
        NXLOG_I(kTag, "pool residency detector: verdict on (%s): the residency runs; self-check over %.0f s of in-world play (%.0f s done) against a mean frame of "
                "%.2f ms and GPU busy %.2f ms without it", d.why.c_str(), kWorldSeconds, d.sums.world_s, d.baseline_frame_ms, d.baseline_gpu_ms);
        arm();
        plan.apply = true;
        plan.why = "the detector's verdict in " + d.state_path + " (self-check running)";
        return plan;
    }
    if (d.selfcheck == "failed") {
        NXLOG_I(kTag, "pool residency detector: an earlier self-check failed (%s): the residency stays off; delete %s or set it in the launcher to try again",
                d.why.c_str(), d.state_path.c_str());
        plan.why = "the detector's self-check failed (" + d.why + ")";
        return plan;
    }
    // an evidence verdict off is not final: every session judges again from nothing (a calm first area must not keep the residency off)
    const bool judged_off = d.verdict == "off";
    if (judged_off) {
        NXLOG_I(kTag, "pool residency detector: last verdict off (%s): this session judges again from nothing", d.why.c_str());
        d.verdict.clear();
        d.why.clear();
    }
    d.phase = Phase::Collect;
    d.sums = !judged_off && version == kStateVersion && sget(st, "phase") == "collect" ? read_sums(st) : Sums{};
    NXLOG_I(kTag, "pool residency detector: hardware eligible (%s, %llu MiB of video memory, resizable BAR off, sparse buffers); collecting in-world evidence for "
            "%.0f s (%.0f s done in earlier sessions), the residency off meanwhile", hw.gpu.c_str(), static_cast<unsigned long long>(hw.vram >> 20), kWorldSeconds,
            d.sums.world_s);
    arm();
    plan.why = "the detector is collecting evidence";
    return plan;
}

void detect_note_fallback(const char* why) {
    std::lock_guard<std::mutex> lk(g_d.mu);
    if (g_d.phase == Phase::Check && g_d.fallback.empty()) g_d.fallback = why;
}

bool detect_active() { return g_d.active.load(std::memory_order_relaxed); }

void detect_note_submit(bool loading) { (loading ? g_d.loading_subs : g_d.world_subs).fetch_add(1, std::memory_order_relaxed); }

void detect_note_pool(int64_t copy_binds, int64_t pool_binds, uint64_t hot_bytes, uint64_t released, bool starved) {
    g_d.copy_binds.store(copy_binds, std::memory_order_relaxed);
    g_d.pool_binds.store(pool_binds, std::memory_order_relaxed);
    g_d.hot.store(hot_bytes, std::memory_order_relaxed);
    g_d.released.store(released, std::memory_order_relaxed);
    g_d.starved.store(starved, std::memory_order_relaxed);
}

}  // namespace nxrt::nvn::be::gpu::pool_detail
