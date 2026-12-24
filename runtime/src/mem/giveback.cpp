// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
// Memory of the private heap that the game does not need just now goes back to the system (giveback.h).
#include "giveback.h"

#if defined(__linux__)

#include <fcntl.h>
#include <sched.h>
#include <sys/mman.h>
#include <sys/sysinfo.h>
#include <unistd.h>
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

#include "nxrt/config.h"
#include "nxrt/gauge.h"
#include "nxrt/log.h"
#include "nxrt/memory.h"
#include "nxrt/write_watch.h"
#include "os_posix_blocks.h"

namespace nxrt::mem::giveback {
namespace {

using Clock = std::chrono::steady_clock;
using std::chrono::microseconds;
using std::chrono::milliseconds;

constexpr const char* kTag = "mem";
constexpr uint64_t kBlock = kNxosBlock;            // 64 KiB: a multiple of every host page size (4 and 16 KiB)
constexpr uint64_t kBatchBlocks = 64;              // blocks per look at what is in memory
constexpr microseconds kSlice{1000};               // work, then a rest: at most a fifth of one core during a lap
constexpr milliseconds kSliceRest{4};
constexpr milliseconds kLapRest{3000};
constexpr std::chrono::seconds kLogEvery{30};
constexpr unsigned kZeroLaps = 2;                  // laps in a row a block must be zero; doubled each time it was dropped and came back
constexpr unsigned kMaxDoublings = 5;
// Idle blocks. 1024 a lap: 64 MiB, so a heap of 4 GiB has had its turn after some four minutes.
constexpr unsigned kHidePerLap = 1024;
constexpr unsigned kHiddenLaps = 3;                // laps a block stays hidden, untouched, before it is packed
constexpr unsigned kWarmLaps = 4;                  // laps a block that was touched is left alone; doubled each time
constexpr unsigned kIncompressibleLaps = 200;
constexpr uint64_t kBusyReturns = 64;              // packed blocks that came back during one lap: the game is on the move, take no more for a while
constexpr unsigned kMaxHoldLaps = 16;
constexpr std::chrono::seconds kRetryDeadline{2};  // one write that keeps faulting for this long is not ours

// /proc/self/pagemap: "in memory" and "mapped only here". The kernel's shared page of zeros, which a page that was only ever read
// shows, has the first without the second and costs nothing.
constexpr uint64_t kPresent = 1ull << 63, kSwapped = 1ull << 62, kOwn = 1ull << 56;

// What is in memory, in the form of the page map. Android does not let an app open that file; mincore stands in for it there. It says less:
// a page of zeros that was only read counts as memory, and one in swap looks like one that never was. So where the system has swap, the
// missing pages of a block that is partly in memory count as swapped, and the block is left alone.
class Resident {
public:
    explicit Resident(uint64_t probe) : page_(static_cast<uint64_t>(sysconf(_SC_PAGESIZE))), fd_(::open("/proc/self/pagemap", O_RDONLY | O_CLOEXEC)) {
        uint64_t entry = 0;
        if (fd_ >= 0 && ::pread(fd_, &entry, sizeof entry, static_cast<off_t>(probe / page_ * sizeof entry)) == sizeof entry) return;
        refused_ = errno;
        if (fd_ >= 0) ::close(fd_);
        fd_ = -1;
    }
    ~Resident() { if (fd_ >= 0) ::close(fd_); }
    Resident(const Resident&) = delete;
    Resident& operator=(const Resident&) = delete;

    uint64_t page() const { return page_; }
    bool page_map() const { return fd_ >= 0; }
    int refused() const { return refused_; }   // errno of the page map
    void begin_lap() {
        struct sysinfo s{};
        swap_ = ::sysinfo(&s) != 0 || s.totalswap != 0;
    }
    // One entry per host page of `blocks` blocks from `at`. False: errno says why.
    bool read(uint64_t at, uint64_t blocks, uint64_t* out) {
        const uint64_t pages = blocks * kBlock / page_, per_block = kBlock / page_;
        if (fd_ >= 0) {
            const ssize_t bytes = static_cast<ssize_t>(pages * sizeof(uint64_t));
            return ::pread(fd_, out, static_cast<size_t>(bytes), static_cast<off_t>(at / page_ * sizeof(uint64_t))) == bytes;
        }
        core_.resize(pages);
        if (::mincore(reinterpret_cast<void*>(at), blocks * kBlock, core_.data()) != 0) {
            if (errno != EAGAIN) return false;
            std::fill(core_.begin(), core_.end(), 0);   // the kernel is short of memory: nothing to see this time
        }
        for (uint64_t b = 0; b < pages; b += per_block) {
            const bool any = std::any_of(&core_[b], &core_[b] + per_block, [](unsigned char c) { return c & 1; });
            for (uint64_t i = b; i < b + per_block; ++i) out[i] = core_[i] & 1 ? kPresent | kOwn : any && swap_ ? kSwapped : 0;
        }
        return true;
    }

private:
    uint64_t page_;
    int fd_;
    int refused_ = 0;
    bool swap_ = true;
    std::vector<unsigned char> core_;
};

struct Block {
    uint8_t zero_laps = 0;
    uint8_t given = 0;    // times dropped
    bool out = false;     // dropped, and nothing written since
    bool taken = false;   // hidden or packed when last seen
    uint8_t warm = 0;     // times it was touched while it was taken
    uint8_t alone = 0;    // laps still to go before it may be hidden (again)
    uint8_t hidden_laps = 0;
};

struct Pass {
    std::mutex m;
    std::condition_variable wake;
    bool stop = false;    // guarded by m
    std::thread thread;
};
Pass& pass() {
    static Pass* const p = new Pass;   // never destroyed: the thread may outlive the statics
    return *p;
}

std::atomic<bool> g_on{false};         // blocks may be read-only for a moment: fence() and the fault handler work
std::atomic<bool> g_pinned{false};
uint64_t g_base = 0, g_size = 0;       // set before g_on
PVOID g_veh = nullptr;

std::atomic<uint64_t> g_given{0}, g_out{0}, g_waits{0};   // bytes given back in all, bytes out now, writes that waited for a step
GaugeHook gauge_given("mem.zero_given", [] { return static_cast<int64_t>(g_given.load(std::memory_order_relaxed)); });
GaugeHook gauge_out("mem.zero_out", [] { return static_cast<int64_t>(g_out.load(std::memory_order_relaxed)); });
GaugeHook gauge_waits("mem.zero_waits", [] { return static_cast<int64_t>(g_waits.load(std::memory_order_relaxed)); });

bool g_zero = false, g_idle = false;   // which of the two run; set before g_on

// Called under the region table's lock: atomics only.
bool in_use(uint64_t lo, uint64_t hi) { return g_pinned.load(std::memory_order_seq_cst) || ww::os_write_in(lo, hi); }

LONG CALLBACK on_fault(EXCEPTION_POINTERS* ep) {
    if (!ep || !ep->ExceptionRecord || ep->ExceptionRecord->ExceptionCode != EXCEPTION_ACCESS_VIOLATION || ep->ExceptionRecord->NumberParameters < 2)
        return EXCEPTION_CONTINUE_SEARCH;
    return settle(ep->ExceptionRecord->ExceptionInformation[1], ep->ExceptionRecord->ExceptionInformation[kFaultAccess]) ? EXCEPTION_CONTINUE_EXECUTION : EXCEPTION_CONTINUE_SEARCH;
}

struct Lap {
    uint64_t resident = 0, dropped = 0, returned = 0, refused = 0;   // bytes; refused: steps the system turned down
    uint64_t hidden = 0, packed = 0, tight = 0, full = 0;            // blocks; tight: did not pack well
    microseconds work{0}, longest_step{0};
};

class Walker {
public:
    explicit Walker(Resident& resident) : resident_(resident), host_page_(resident.page()), blocks_(g_size / kBlock) {}

    // One lap over the heap. False when the pass was told to end or what is in memory cannot be read.
    bool lap(Lap& l) {
        const uint64_t per_block = kBlock / host_page_;
        begin_idle_lap();
        resident_.begin_lap();
        std::vector<uint64_t> map(kBatchBlocks * per_block);
        auto begin = Clock::now();
        for (uint64_t b = 0; b < blocks_.size(); b += kBatchBlocks) {
            const uint64_t n = std::min<uint64_t>(kBatchBlocks, blocks_.size() - b);
            if (!resident_.read(g_base + b * kBlock, n, map.data())) {
                NXLOG_W(kTag, "giveback: reading %s failed (errno %d): off from here on", resident_.page_map() ? "the page map" : "mincore", errno);
                return false;
            }
            for (uint64_t i = 0; i < n; ++i) {
                visit(b + i, map.data() + i * per_block, per_block, l);
                const auto worked = std::chrono::duration_cast<microseconds>(Clock::now() - begin);
                if (worked < kSlice) continue;
                l.work += worked;
                if (rest(kSliceRest)) return false;
                begin = Clock::now();
            }
        }
        l.work += std::chrono::duration_cast<microseconds>(Clock::now() - begin);
        return true;
    }

    // Waits. True when the pass was told to end.
    static bool rest(milliseconds t) {
        Pass& p = pass();
        std::unique_lock lk(p.m);
        return p.wake.wait_for(lk, t, [&p] { return p.stop; }) || g_pinned.load(std::memory_order_relaxed);
    }

private:
    // Many packed blocks came back since the last lap: the game goes somewhere else. Taking more now would only be undone.
    void begin_idle_lap() {
        if (!g_idle) return;
        const uint64_t back = nxos_block_stats().shown_packed;
        if (back - seen_back_ > kBusyReturns) hold_ = next_hold_ = std::min(next_hold_ * 2, kMaxHoldLaps);
        else if (hold_) --hold_;
        else next_hold_ = 1;
        seen_back_ = back;
        may_hide_ = hold_ ? 0 : kHidePerLap;
    }

    // A block that is hidden or packed. False: it is neither.
    bool taken(uint64_t index, Block& b, Lap& l) {
        const uint64_t block = g_base + index * kBlock;
        const NxosBlockState state = nxos_block_state(block);
        if (state == NxosBlockState::Shown) {
            if (b.taken) {   // touched
                b.taken = false;
                b.alone = static_cast<uint8_t>(std::min<unsigned>(kWarmLaps << b.warm, 255));
                if (b.warm < kMaxDoublings) ++b.warm;
            }
            return false;
        }
        if (state == NxosBlockState::Packed || hold_ || ++b.hidden_laps < kHiddenLaps) return true;
        const NxosBlock r = nxos_block_pack(block);
        if (r == NxosBlock::Done) ++l.packed;
        if (r == NxosBlock::Failed) l.refused += kBlock;
        if (r != NxosBlock::Incompressible && r != NxosBlock::Full) return true;
        ++(r == NxosBlock::Full ? l.full : l.tight);
        b.taken = false;
        b.alone = kIncompressibleLaps;
        return true;
    }

    void hide(uint64_t index, Block& b, Lap& l) {
        if (b.alone) --b.alone;
        else if (may_hide_ && nxos_block_hide(g_base + index * kBlock, in_use) == NxosBlock::Done) {
            --may_hide_;
            ++l.hidden;
            b.taken = true;
            b.hidden_laps = 0;
        }
    }

    void visit(uint64_t index, const uint64_t* entry, uint64_t pages, Lap& l) {
        Block& b = blocks_[index];
        if (g_idle && taken(index, b, l)) return;
        uint64_t own = 0;
        bool swapped = false;
        for (uint64_t i = 0; i < pages; ++i) {
            swapped |= (entry[i] & kSwapped) != 0;
            own += (entry[i] & (kPresent | kOwn)) == (kPresent | kOwn) ? host_page_ : 0;
        }
        l.resident += own;
        if (b.out && (own || swapped)) {
            b.out = false;
            l.returned += kBlock;
            g_out.fetch_sub(kBlock, std::memory_order_relaxed);
        }
        if (!own || swapped) {   // nothing to gain, or a look would bring pages back from swap
            b.zero_laps = 0;
            return;
        }
        if (!g_zero) return hide(index, b, l);
        const bool give = b.zero_laps + 1u >= kZeroLaps << std::min<unsigned>(b.given, kMaxDoublings);
        const auto t0 = Clock::now();
        const NxosBlock r = nxos_zero_block(g_base + index * kBlock, give, in_use);
        if (r == NxosBlock::Zero) {
            ++b.zero_laps;   // stays below the largest number of laps asked for (64)
            return;
        }
        b.zero_laps = 0;
        if (r == NxosBlock::Failed) l.refused += kBlock;
        if (r == NxosBlock::NotZero && g_idle) hide(index, b, l);
        if (r != NxosBlock::Done) return;
        l.longest_step = std::max(l.longest_step, std::chrono::duration_cast<microseconds>(Clock::now() - t0));
        l.dropped += own;
        b.out = true;
        b.given = static_cast<uint8_t>(std::min(b.given + 1, 255));
        g_given.fetch_add(own, std::memory_order_relaxed);
        g_out.fetch_add(kBlock, std::memory_order_relaxed);
    }

    Resident& resident_;
    uint64_t host_page_;
    std::vector<Block> blocks_;
    uint64_t seen_back_ = 0;
    unsigned hold_ = 0, next_hold_ = 1, may_hide_ = 0;
};

// What happened since the last lines, and what it cost.
class Report {
public:
    void add(const Lap& l) {
        ++laps_;
        sum_.resident = l.resident - l.dropped;   // hidden blocks count, packed ones do not
        sum_.dropped += l.dropped;
        sum_.returned += l.returned;
        sum_.refused += l.refused;
        sum_.hidden += l.hidden;
        sum_.packed += l.packed;
        sum_.tight += l.tight;
        sum_.full += l.full;
        sum_.work += l.work;
        sum_.longest_step = std::max(sum_.longest_step, l.longest_step);
    }
    void write(bool last) {
        const auto now = Clock::now();
        if (!last && now - since_ < kLogEvery) return;
        const double secs = std::chrono::duration<double>(now - since_).count();
        if (g_zero && (sum_.dropped || sum_.returned || last))
            NXLOG_I(kTag, "zero_giveback: %llu MiB given back in %.0f s, %llu MiB in use again; %llu MiB out now; longest step %lld us", mib(sum_.dropped), secs,
                    mib(sum_.returned), mib(g_out.load()), static_cast<long long>(sum_.longest_step.count()));
        const NxosBlockStats s = nxos_block_stats();
        const uint64_t back = s.shown_packed - before_.shown_packed, touched = s.shown_hidden - before_.shown_hidden;
        if (g_idle && (sum_.hidden || sum_.packed || back || touched || last))
            NXLOG_I(kTag, "idle_pack: %llu MiB packed now into %llu MiB; in %.0f s: %llu blocks hidden, %llu of them touched, %llu packed, %llu not worth it, "
                          "%llu without room, %llu unpacked (average %.0f us, longest %.0f us)",
                    mib(s.packed * kBlock), mib(s.store_bytes), secs, ull(sum_.hidden), ull(touched), ull(sum_.packed), ull(sum_.tight), ull(sum_.full), ull(back),
                    back ? static_cast<double>(s.unpack_ns - before_.unpack_ns) / 1000.0 / static_cast<double>(back) : 0.0, static_cast<double>(s.unpack_ns_max) / 1000.0);
        if (sum_.dropped || sum_.returned || sum_.refused || sum_.hidden || back || touched || last)
            NXLOG_I(kTag, "giveback: heap resident %llu MiB; %u laps, %.1f ms of work a lap; %llu MiB refused by the system, %llu accesses waited so far", mib(sum_.resident),
                    laps_, static_cast<double>(sum_.work.count()) / 1000.0 / std::max(laps_, 1u), mib(sum_.refused), ull(g_waits.load()));
        sum_ = Lap{};
        laps_ = 0;
        since_ = now;
        before_ = s;
        nxos_block_stats_reset_max();
    }

private:
    static unsigned long long ull(uint64_t v) { return v; }
    static unsigned long long mib(uint64_t bytes) { return bytes >> 20; }
    Lap sum_;
    unsigned laps_ = 0;
    Clock::time_point since_ = Clock::now();
    NxosBlockStats before_;
};

void run(std::unique_ptr<Resident> resident) {
    log_set_thread_name("mem-giveback");
    Walker w(*resident);
    Report report;
    for (bool going = true; going;) {
        Lap l;
        going = w.lap(l) && !Walker::rest(kLapRest);
        report.add(l);
        report.write(!going);
    }
    nxos_blocks_close();
}

}  // namespace

void start(uint64_t base, uint64_t size) {
    const bool zero = config_get_bool("memory", "zero_giveback", false);
    const int64_t store_mb = std::min<int64_t>(config_get_int("memory", "idle_pack_mb", 0), 4096);
    if (!zero && store_mb <= 0) return;
    Pass& p = pass();
    if (p.thread.joinable()) return;
    auto resident = std::make_unique<Resident>(base);
    std::vector<uint64_t> first(kBlock / resident->page());
    if (!resident->read(base, 1, first.data())) {
        NXLOG_W(kTag, "giveback: off, neither the page map (errno %d) nor mincore (errno %d) says what is in memory", resident->refused(), errno);
        return;
    }
    if (!g_veh) g_veh = AddVectoredExceptionHandler(1, on_fault);
    if (!g_veh) {
        NXLOG_W(kTag, "giveback: off, no fault handler");
        return;
    }
    const char* const why = store_mb > 0 ? nxos_blocks_open(base, size, static_cast<uint64_t>(store_mb) << 20) : nullptr;
    if (why) NXLOG_W(kTag, "idle_pack_mb: off, %s", why);
    g_zero = zero;
    g_idle = store_mb > 0 && !why;
    g_base = base;
    g_size = size;
    g_given.store(0);
    g_out.store(0);
    g_waits.store(0);
    g_pinned.store(false);
    p.stop = false;   // no thread runs
    // Where huge pages are on for every program the kernel would put a dropped block's memory back to make one.
    ::madvise(reinterpret_cast<void*>(base), size, MADV_NOHUGEPAGE);
    g_on.store(true, std::memory_order_seq_cst);
    const bool page_map = resident->page_map();
    p.thread = std::thread(run, std::move(resident));
    NXLOG_I(kTag, "giveback on: blocks of zeros %s, idle blocks %s (store of at most %lld MiB%s%s); memory in use is seen by %s", g_zero ? "go back to the system" : "stay", g_idle ? "are packed" : "stay",
            static_cast<long long>(g_idle ? store_mb : 0), g_idle ? ", filled again " : "", g_idle ? nxos_blocks_way() : "",
            page_map ? "the page map" : "mincore, the page map is refused: pages of zeros that were only read count as resident, swap is not seen");
}

void stop() {
    Pass& p = pass();
    if (!p.thread.joinable()) return;
    {
        std::lock_guard lk(p.m);
        p.stop = true;
    }
    p.wake.notify_all();
    p.thread.join();
    g_on.store(false, std::memory_order_seq_cst);
}

void fence(const void* p, uint64_t n) {
    if (g_on.load(std::memory_order_seq_cst)) nxos_blocks_fence(reinterpret_cast<uint64_t>(p), n);
}

// Also answers for a pool cell on its way to another mapping (os_android_ahb.cpp, read-only without the region table knowing): the
// write runs again until the move is over.
bool settle(uint64_t addr, uint64_t access) {
    if (!g_on.load(std::memory_order_acquire) || addr < g_base || addr >= g_base + g_size || !nxos_blocks_settle(addr, access)) return false;
    thread_local uint64_t last_addr = 0;
    thread_local Clock::time_point first, last;
    const auto now = Clock::now();
    if (addr != last_addr || now - last > milliseconds(100)) {
        last_addr = addr;
        first = now;
        g_waits.fetch_add(1, std::memory_order_relaxed);
    } else {
        if (now - first > kRetryDeadline) return false;   // the crash handler reports it
        sched_yield();
    }
    last = now;
    return true;
}

void pages_pinned() {
    if (!g_on.load(std::memory_order_seq_cst) || g_pinned.exchange(true, std::memory_order_seq_cst)) return;
    nxos_blocks_fence(g_base, g_size);
    NXLOG_W(kTag, "giveback: off from here on, a memory pool is imported at its own address and the GPU keeps its pages");
}

}  // namespace nxrt::mem::giveback

#else

namespace nxrt::mem::giveback {
void start(uint64_t, uint64_t) {}
void stop() {}
void fence(const void*, uint64_t) {}
bool settle(uint64_t, uint64_t) { return false; }
void pages_pinned() {}
}  // namespace nxrt::mem::giveback

#endif
