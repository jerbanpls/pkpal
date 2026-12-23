// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
// Internal to src/kernel: a thread of the game and the calls on it (thread.cpp).
#pragma once
#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "nxrt/abi.h"
#include "nxrt/kernel.h"

namespace nxrt::kernel {

// The preferred core and the cores allowed, in one word: nobody sees one without the other.
struct Cores {
    int32_t preferred = 0;    // -1: none
    uint32_t mask = 1;
};

// One group per writer. The groups other threads write often start a cache line of their own, away from the registers.
class GuestThread final : public KernelObject, public std::enable_shared_from_this<GuestThread> {
public:
    static constexpr ObjectKind kKind = ObjectKind::Thread;

    // How far the thread is. Relaxed everywhere but at the step to Running, which hands the host fields to the thread itself: whoever needs
    // more than the stage gets it from a lock (the kernel lock for waiters) or from host_handle().
    enum class Stage : uint8_t { New, Starting, Running, Ended };

    GuestThread() : GuestThread(0, {}, 0, 44, {}) {}   // stands for a host thread in the wait code: no game thread behind it
    GuestThread(uint64_t number, std::string label, uint64_t entry_point, int32_t prio, Cores c)
        : KernelObject(kKind), id(number), name(std::move(label)), entry(entry_point), priority(prio), cores(c) {}
    ~GuestThread() override;

    bool ready() const override { return stage.load(std::memory_order_relaxed) == Stage::Ended; }

    // ---- fixed before another thread can find the object ----
    const uint64_t id;
    const std::string name;
    const uint64_t entry;
    uint32_t handle = 0;                            // the number it was created with

    // ---- the thread's own ----
    ::Ctx ctx{};                                    // the reports read it while the thread runs, on purpose
    uint32_t kernel_calls = 0;
    std::atomic<int32_t> last_processor{-1};        // relaxed, as all counters and hints here: a number that orders nothing
    std::atomic<uint64_t> yields{0};
    std::shared_ptr<GuestThread> running_ref;       // to itself: set by the starter, given up by the thread at its end

    // ---- scheduling: thread calls of any game thread, the starvation guard ----
    alignas(64) std::atomic<int32_t> priority;      // relaxed, as cores: a reader may act on the old value once more
    std::atomic<Cores> cores;
    std::atomic<Stage> stage{Stage::New};
    std::atomic<bool> boosted{false};               // relaxed: its yields keep the processor for now
    std::atomic<uint64_t> host_processors{0};       // relaxed: the affinity it was given, for the report
    uint64_t yields_reported = 0;                   // under the yield census's lock

    // The host thread, null and 0 until there is one. The handle is written last (release) and read first (acquire): with it comes the
    // number. It stays open as long as the object.
    void set_host(void* host_handle, uint32_t host_tid) {
        host_tid_.store(host_tid, std::memory_order_relaxed);
        host_handle_.store(host_handle, std::memory_order_release);
    }
    void* host_handle() const { return host_handle_.load(std::memory_order_acquire); }
    uint32_t host_tid() const { return host_tid_.load(std::memory_order_relaxed); }

    // ---- waiting (kernel_sync.cpp): written by wakers. The two atomics are read without the kernel lock, the rest only under it ----
    struct Wait {
        std::atomic<uint32_t> sleep_word{0};        // changed by every wake: what the host's wait on an address looks at
        std::atomic<bool> woken{false};             // release and acquire: carries what the waker wrote, woken_at_ns too
        bool cancelled = false;
        uint32_t tag = 0;
        void* condition = nullptr;                  // a CONDITION_VARIABLE; null is its start value
        uint64_t mutex = 0;                         // of a condition wait
        uint64_t woken_at_ns = 0;                   // [diag] sync_stats
    };
    alignas(64) Wait wait;

private:
    std::atomic<uint32_t> host_tid_{0};
    std::atomic<void*> host_handle_{nullptr};
};
static_assert(std::atomic<Cores>::is_always_lock_free);

// The calling thread's object, null on a host thread that is no game thread. Read several times per kernel call.
extern constinit thread_local GuestThread* t_this_thread;
inline GuestThread* this_thread() { return t_this_thread; }

struct ThreadSpec {
    uint64_t entry = 0, arg = 0, stack_top = 0;
    int32_t priority = 44;
    int32_t core = -2;                              // -2: the process's default, -1: no preference
    std::string name;                               // empty: "guest-" and the id
};
uint32_t create_thread(const ThreadSpec& spec);     // its handle, or 0
uint32_t start_thread(uint32_t handle);             // a result code
void end_thread();                                  // the calling thread; does not return
std::vector<std::shared_ptr<GuestThread>> all_threads();
bool set_thread_priority(GuestThread& t, int32_t priority);                 // false: not 0..63
bool set_thread_cores(GuestThread& t, int32_t preferred, uint64_t mask);    // false: no usable core in the mask
int32_t game_core_count();                          // the cores an application has: 6 on Switch 2, else 3

}  // namespace nxrt::kernel
