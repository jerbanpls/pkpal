// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
// The compute half of the shader preparation (nvn_backend.h prepare_shaders): builds the pipeline of every compute shader the game is known
// to load, before it runs. The big ones cost a small GPU's driver up to ten seconds each. The game asks for all of them while it starts and
// the background thread needs minutes for the queue, so the first town was reached first and its dispatch stood still for the build.
//
// Which shaders: the order file ([nvn] shader_order), which the first run after Set up has written. There is no state file: what the driver
// still has is made in a moment, and what it dropped is made again. They go into the pipeline cache as in play: written at the end.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "nxrt/log.h"
#include "nvn_gpu_internal.h"
#include "nvn_pipeline.h"
#include "nvn_thread.h"

namespace nxrt::nvn::be::gpu {
namespace {
constexpr const char* kTag = "nvn";
constexpr double kSlowMs = 1000;
using Clock = std::chrono::steady_clock;
double ms_since(Clock::time_point t0) { return std::chrono::duration<double, std::milli>(Clock::now() - t0).count(); }
}  // namespace

bool compute_prepare(const PrepareOptions& o, PrepareResult* r) {
    const std::vector<std::string> list = shader_cache().ordered_compute();
    if (list.empty()) return false;
    const auto t0 = Clock::now();
    std::vector<const TranslatedShader*> todo;
    for (const std::string& hash : list) {
        if (const TranslatedShader* cs = shader_cache().load_stub(hash)) todo.push_back(cs);
        else ++r->missing_shaders;
    }
    // the longest first: one of them left for the end would be waited for with the other threads idle
    std::stable_sort(todo.begin(), todo.end(), [](const TranslatedShader* a, const TranslatedShader* b) { return a->spirv_words > b->spirv_words; });
    const unsigned hw = std::max(1u, std::thread::hardware_concurrency());
    const size_t threads = std::min<size_t>(todo.size(), o.threads > 0 ? static_cast<size_t>(o.threads) : hw > 3 ? hw - 2 : 1);
    std::atomic<size_t> next{0};
    std::atomic<bool> cancel{false};
    std::mutex mu;                                 // done, prepared, failed, slow, the progress call
    uint64_t done = 0, prepared = 0, failed = 0, slow = 0;
    auto work = [&] {
        set_compile_thread_priority(false);
        for (size_t i; !cancel.load() && (i = next.fetch_add(1)) < todo.size();) {
            const auto t = Clock::now();
            const bool ok = compute_build_ahead(todo[i]);
            const double ms = ms_since(t);
            if (ms >= kSlowMs) NXLOG_I(kTag, "compute prepared %s (%u KB): %.0f ms", todo[i]->hash.c_str(), todo[i]->spirv_words / 256, ms);
            std::lock_guard<std::mutex> lk(mu);
            ++done;
            ++(ok ? prepared : failed);
            if (ms >= kSlowMs) ++slow;
            if (o.progress && !o.progress(done, todo.size())) cancel.store(true);
        }
    };
    std::vector<BigThread> pool(threads ? threads - 1 : 0);
    for (BigThread& t : pool) t.start("nvn-cs-prepare", 16, work);
    work();
    for (BigThread& t : pool) t.join();
    r->compute = prepared;
    r->failed += failed;
    r->cancelled = cancel.load();
    const double seconds = ms_since(t0) / 1000.0;
    r->seconds += seconds;
    NXLOG_I(kTag, "compute preparation: %llu of %zu shaders built on %zu threads in %.1f s, %llu of them over %.0f ms, %llu failed, %llu not in the cache%s",
            static_cast<unsigned long long>(prepared), list.size(), threads, seconds, static_cast<unsigned long long>(slow), kSlowMs,
            static_cast<unsigned long long>(failed), static_cast<unsigned long long>(r->missing_shaders), r->cancelled ? "; stopped early" : "");
    return true;
}

}  // namespace nxrt::nvn::be::gpu
