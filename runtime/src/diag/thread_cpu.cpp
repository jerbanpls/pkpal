// SPDX-License-Identifier: GPL-3.0-or-later
// Thread CPU table: see thread_cpu.h.
//
// One sample: the thread list of this process (a toolhelp snapshot), GetThreadTimes on a query-only handle per thread, GetProcessTimes for
// the whole process. A handle is opened the first time a thread is listed and kept until the thread is gone from the list, so its last
// interval is still counted and its id cannot be given to another thread while it is tracked. A thread first listed now that was created
// after the previous sample counts from zero; one that started and ended between two samples is never listed and shows only as the
// difference between the process and the threads ("ended").
//
// The line (tag "tcpu"), numbers in ms of CPU per second of wall time, then the same as percent of one processor:
//   thread cpu over 10.0 s on 8 cpus, ms/s (% of one): process 4840 (484.0%), threads 4801 (480.1%); main 912 (91.2%), nvn-render 896 (89.6%),
//   nvn-gpl x6 410 (41.0%), tid 4312 133 (13.3%), ...; 37 more 21 (2.1%); ended 39 (3.9%)
// Threads with the same name are one entry ("x6" = six threads); a thread without a name is "tid <host thread id>". The entries are the
// kRows busiest, sorted; "more" is every other thread together.
//
// On Linux and Android the sample is the kernel's own list (os/os_thread_times.h), with the kernel's thread names, which log_set_thread_name sets
// too: it has the graphics driver's and Java's threads. There an entry also says how long its threads were ready to run while no processor was
// free for them ("+35 waiting", ms/s): much of it means too few processors, little of it with a slow frame means the thread waited for something else.
#include "thread_cpu.h"

#include <windows.h>
#include <tlhelp32.h>

#include <algorithm>
#include <cstdio>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "nxrt/config.h"
#include "nxrt/diag.h"
#include "nxrt/log.h"
#include "nxrt/qpc.h"
#include "../os/os_thread_times.h"

namespace nxrt::diag {
namespace {

constexpr const char* kTag = "tcpu";
constexpr size_t kRows = 16;
constexpr double kListMs = 0.5;      // an entry with less than this many ms/s is not listed (it goes into "more")
constexpr double kPeggedMs = 950.0;  // >= 95% of one core across consecutive intervals triggers a stack sample (#1297)
constexpr double kPeggedMinSecs = 5.0;

uint64_t ft64(const FILETIME& f) { return static_cast<uint64_t>(f.dwHighDateTime) << 32 | f.dwLowDateTime; }

struct Tracked {
    HANDLE h = nullptr;
    uint64_t created = 0;
    uint64_t cpu = 0;                // kernel + user time at the previous sample, 100 ns units
    uint64_t wait = 0;               // Linux: time ready without a processor at the previous sample, 100 ns units
    uint32_t hot_streak = 0;         // consecutive sample intervals at >= kPeggedMs
    bool fresh = true;               // opened in this sample: `created` and `cpu` are not read yet
    bool listed = true;              // in this sample's thread list
};

struct State {
    bool read = false, on = false;
    std::unordered_map<uint32_t, Tracked> threads;      // by host thread id
    uint64_t at_ticks = 0;           // qpc of the previous sample (0 = none yet)
    uint64_t at_time = 0;            // system time of the previous sample, to tell a thread created since
    uint64_t proc_cpu = 0;
};

struct Name {
    uint64_t created = 0;
    std::string name;
};

struct Row {
    std::string label;
    unsigned count = 0;
    uint64_t cpu = 0;                // 100 ns units used in the interval
    uint64_t wait = 0;               // 100 ns units ready without a processor in the interval (Linux)
};

struct Pegged {
    uint32_t tid = 0;
    std::string label;
    double pct = 0;
    uint32_t streak = 0;
};

// What one sample adds up to.
struct Sample {
    std::vector<Row> rows;
    std::unordered_map<std::string, size_t> by_label;
    std::vector<Pegged> pegged;
    uint64_t threads_cpu = 0;        // 100 ns units

    void add(uint32_t tid, const std::string& label, uint64_t used, uint64_t waited, Tracked& t, double secs) {
        threads_cpu += used;
        auto [slot, added] = by_label.try_emplace(label, rows.size());
        if (added) rows.push_back(Row{label});
        Row& r = rows[slot->second];
        r.count++;
        r.cpu += used;
        r.wait += waited;
        if (!t.listed || secs < kPeggedMinSecs) return;
        const double ms = static_cast<double>(used) / 10000.0 / secs;
        if (ms < kPeggedMs) {
            t.hot_streak = 0;
            return;
        }
        t.hot_streak++;
        if (t.hot_streak == 2 || t.hot_streak == 3) pegged.push_back(Pegged{tid, label, ms / 10.0, t.hot_streak});
    }
};

#if defined(__linux__)

// Reads every thread's times. False when the list could not be read. A thread first listed now counts from zero: its start is not compared,
// so a thread id the kernel gave out again between two samples is told by its CPU time going back.
bool sample_threads(State& s, uint64_t, bool have_prev, double secs, Sample& out) {
    const std::vector<os::ThreadTimes> now = os::thread_times();
    if (now.empty()) return false;
    for (auto& kv : s.threads) kv.second.listed = false;
    for (const os::ThreadTimes& n : now) {
        const uint32_t tid = static_cast<uint32_t>(n.tid);
        Tracked& t = s.threads[tid];
        t.listed = true;
        const uint64_t cpu = n.cpu_ns / 100, wait = n.wait_ns / 100;
        if (cpu < t.cpu) t = Tracked{};
        if (have_prev) out.add(tid, n.name[0] ? n.name : "tid " + std::to_string(tid), cpu - t.cpu, wait > t.wait ? wait - t.wait : 0, t, secs);
        t.cpu = cpu;
        t.wait = wait;
    }
    std::erase_if(s.threads, [](const auto& kv) { return !kv.second.listed; });
    return true;
}

#else

// Marks the tracked threads that are still in the process and opens the new ones. False when the list could not be read.
bool list_threads(State& s) {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snap == INVALID_HANDLE_VALUE) return false;
    for (auto& kv : s.threads) kv.second.listed = false;
    THREADENTRY32 te;
    te.dwSize = sizeof te;
    const DWORD pid = GetCurrentProcessId();
    if (Thread32First(snap, &te)) do {
        if (te.th32OwnerProcessID != pid) continue;
        auto it = s.threads.find(te.th32ThreadID);
        if (it != s.threads.end()) {
            it->second.listed = true;
            continue;
        }
        Tracked t;
        t.h = OpenThread(THREAD_QUERY_LIMITED_INFORMATION, FALSE, te.th32ThreadID);
        if (t.h) s.threads.emplace(te.th32ThreadID, t);
    } while (Thread32Next(snap, &te));
    CloseHandle(snap);
    return true;
}

// Reads every thread's times. False when the list could not be read.
bool sample_threads(State& s, uint64_t prev_time, bool have_prev, double secs, Sample& out) {
    if (!list_threads(s)) return false;
    std::unordered_map<uint32_t, Name> names;
    log_each_thread_name(
        [](uint32_t tid, uint64_t made, const char* name, void* user) {
            if (name[0]) (*static_cast<std::unordered_map<uint32_t, Name>*>(user))[tid] = Name{made, name};
        },
        &names);
    for (auto it = s.threads.begin(); it != s.threads.end();) {
        Tracked& t = it->second;
        uint64_t used = 0;
        FILETIME created, exited, kernel_t, user_t;
        if (GetThreadTimes(t.h, &created, &exited, &kernel_t, &user_t)) {
            const uint64_t cpu = ft64(kernel_t) + ft64(user_t);
            if (t.fresh) {
                t.created = ft64(created);
                t.cpu = (have_prev && t.created >= prev_time) ? 0 : cpu;     // created since the previous sample: all of it is this interval's
                t.fresh = false;
            }
            used = cpu > t.cpu ? cpu - t.cpu : 0;
            t.cpu = cpu;
        }
        if (have_prev) {
            auto nm = names.find(it->first);
            out.add(it->first, (nm != names.end() && nm->second.created == t.created) ? nm->second.name : "tid " + std::to_string(it->first), used, 0, t, secs);
        }
        if (!t.listed) {             // ended: its last interval is counted above
            CloseHandle(t.h);
            it = s.threads.erase(it);
        } else {
            ++it;
        }
    }
    return true;
}

#endif

}  // namespace

void thread_cpu_tick() {
    static State s;                  // the hitch monitor thread is the only caller
    if (!s.read) {
        s.read = true;
        s.on = config_get_bool("diag", "thread_cpu", true);
        if (s.on) NXLOG_I(kTag, "thread CPU table: one line with every frame summary ([diag] thread_cpu)");
    }
    if (!s.on) return;

    const uint64_t now_ticks = qpc::ticks();
    FILETIME ft_now, created, exited, kernel_t, user_t;
    GetSystemTimeAsFileTime(&ft_now);
    const uint64_t now_time = ft64(ft_now);
    uint64_t proc_cpu = s.proc_cpu;
    if (GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel_t, &user_t)) proc_cpu = ft64(kernel_t) + ft64(user_t);
    const bool have_prev = s.at_ticks != 0;
    const double secs = have_prev ? static_cast<double>(now_ticks - s.at_ticks) / static_cast<double>(qpc::freq()) : 0;
    Sample sample;
    if (!sample_threads(s, s.at_time, have_prev, secs, sample)) return;
    std::vector<Row>& rows = sample.rows;
    const uint64_t threads_cpu = sample.threads_cpu;

    const uint64_t proc_used = proc_cpu > s.proc_cpu ? proc_cpu - s.proc_cpu : 0;
    s.at_ticks = now_ticks;
    s.at_time = now_time;
    s.proc_cpu = proc_cpu;
    if (!(secs > 0)) return;         // the first sample only sets the baselines

    auto ms_s = [secs](uint64_t cpu) { return static_cast<double>(cpu) / 10000.0 / secs; };
    std::sort(rows.begin(), rows.end(), [](const Row& a, const Row& b) { return a.cpu != b.cpu ? a.cpu > b.cpu : a.label < b.label; });
    char b[160];
    std::snprintf(b, sizeof b, "thread cpu over %.1f s on %u cpus, ms/s (%% of one): process %.0f (%.1f%%), threads %.0f (%.1f%%)", secs,
                  std::max(1u, std::thread::hardware_concurrency()), ms_s(proc_used), ms_s(proc_used) / 10.0, ms_s(threads_cpu), ms_s(threads_cpu) / 10.0);
    std::string line = b;
    size_t shown = 0;
    unsigned more_threads = 0;
    uint64_t more_cpu = 0;
    for (const Row& r : rows) {
        if (shown < kRows && ms_s(r.cpu) >= kListMs) {
            char cnt[16] = "";
            if (r.count > 1) std::snprintf(cnt, sizeof cnt, " x%u", r.count);
            std::snprintf(b, sizeof b, "%s%.60s%s %.0f (%.1f%%)", shown ? ", " : "; ", r.label.c_str(), cnt, ms_s(r.cpu), ms_s(r.cpu) / 10.0);
            line += b;
            if (ms_s(r.wait) >= 1.0) {
                std::snprintf(b, sizeof b, " +%.0f waiting", ms_s(r.wait));
                line += b;
            }
            shown++;
        } else {
            more_threads += r.count;
            more_cpu += r.cpu;
        }
    }
    if (more_threads) {
        std::snprintf(b, sizeof b, "; %u more %.0f (%.1f%%)", more_threads, ms_s(more_cpu), ms_s(more_cpu) / 10.0);
        line += b;
    }
    const uint64_t ended = proc_used > threads_cpu ? proc_used - threads_cpu : 0;
    std::snprintf(b, sizeof b, "; ended %.0f (%.1f%%)", ms_s(ended), ms_s(ended) / 10.0);
    line += b;
    NXLOG_I(kTag, "%s", line.c_str());

    for (const Pegged& p : sample.pegged) {
        const std::string dump = diag_dump_thread(p.tid);
        if (dump.empty()) continue;  // not a registered thread
        NXLOG_W(kTag, "thread %.60s (tid %u) pegged at %.1f%% for %u consecutive intervals (~%.0f s); stack sample:",
                p.label.c_str(), p.tid, p.pct, p.streak, p.streak * secs);
        size_t pos = 0;
        while (pos < dump.size()) {
            size_t eol = dump.find('\n', pos);
            if (eol == std::string::npos) eol = dump.size();
            const std::string dl = dump.substr(pos, eol - pos);
            if (!dl.empty()) NXLOG_W(kTag, "  %s", dl.c_str());
            pos = eol + 1;
        }
    }
}

}  // namespace nxrt::diag
