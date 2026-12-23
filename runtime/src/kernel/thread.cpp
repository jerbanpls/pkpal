// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
// Game threads: one host thread for each, with the registers and the thread-local memory the game's code expects, and the list of all.
//
// The list keeps every thread until it has ended and nothing else refers to it. A running thread keeps itself (running_ref), so the game
// may close the handle at once. Its host thread is made suspended and let go when all that others set for it is set.
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <bit>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "guest_thread.h"
#include "kernel_internal.h"
#include "nxrt/config.h"
#include "nxrt/diag.h"
#include "nxrt/dispatch.h"
#include "nxrt/game.h"
#include "nxrt/gauge.h"
#include "nxrt/kernel.h"
#include "nxrt/log.h"
#include "nxrt/memory.h"
#include "nxrt/module.h"

namespace nxrt::kernel {

constinit thread_local GuestThread* t_this_thread = nullptr;

namespace {

using Stage = GuestThread::Stage;

constexpr const char* kTag = "kernel";
constexpr uint64_t kFirstId = 0x50;
constexpr int32_t kMainPriority = 44, kMainCore = 0;             // the game's own description file says so
constexpr uint64_t kSdkThreadPointer = 0x1F0;                    // in the thread-local region: where the SDK looks for the static block
constexpr uint64_t kStaticBlockSpare = 0x100;                    // room after the image
constexpr uint64_t kReadWrite = 3;

// Never destroyed: game threads may still run while the program's statics go. The lock is a leaf: nothing is called with it held.
struct ThreadList {
    std::mutex mu;
    std::vector<std::shared_ptr<GuestThread>> threads;
};
ThreadList& list() {
    static ThreadList& l = *new ThreadList;
    return l;
}

void add_to_list(std::shared_ptr<GuestThread> t) {
    std::vector<std::shared_ptr<GuestThread>> gone;              // destroyed after the lock
    ThreadList& l = list();
    std::lock_guard lk(l.mu);
    // A count of 1 stays 1: without a handle and without its own reference nobody but the list can give out another.
    const auto first_gone = std::partition(l.threads.begin(), l.threads.end(), [](const auto& have) {
        return have->stage.load(std::memory_order_relaxed) != Stage::Ended || have.use_count() > 1;
    });
    gone.assign(std::move_iterator(first_gone), std::move_iterator(l.threads.end()));
    l.threads.erase(first_gone, l.threads.end());
    l.threads.push_back(std::move(t));
}

// The game's core number as the console takes it: -2 is the process's default, one above the last (a system core) the last.
int32_t usable_core(int32_t core) { return core == -2 ? kMainCore : std::min(core, game_core_count() - 1); }

// The static thread-local block with the first module's initial image; its address, 0 without memory.
uint64_t make_static_block() {
    const TlsInfo& image = module_tls_template();
    const uint64_t bytes = std::max(mem::kPage, image.tp_offset + image.mem_size + kStaticBlockSpare);
    const uint64_t block = mem::alloc_kernel((bytes + mem::kPage - 1) & ~(mem::kPage - 1), std::max(image.align, mem::kPage));
    if (block && image.file_size)
        std::memcpy(reinterpret_cast<void*>(block + image.tp_offset), reinterpret_cast<const void*>(image.init_addr), image.file_size);
    return block;
}

// The registers at the first instruction. False: no memory.
bool set_registers(::Ctx& c, const ThreadSpec& spec) {
    const uint64_t region = mem::alloc_kernel(mem::kPage);
    const uint64_t block = region ? make_static_block() : 0;
    if (!block) return false;
    std::memcpy(reinterpret_cast<void*>(region + kSdkThreadPointer), &block, sizeof block);
    c.x[0] = spec.arg;
    c.x[31] = spec.stack_top;
    c.tpidrro = region;
    c.tpidr = block;
    c.ex_addr = ~uint64_t{0};
    return true;
}

// Puts the object's priority and cores on its host thread. The caller has just written them, or the host handle: without the fence it and
// a thread that writes the other at that moment could each miss what the other wrote, and the host would keep the old values.
void place(GuestThread& t) {
    std::atomic_thread_fence(std::memory_order_seq_cst);
    place_thread(t);
}

// Gives t its host thread. After it others count t as running, and the host thread itself may go on as t.
void set_running(const std::shared_ptr<GuestThread>& t, HANDLE host, DWORD tid) {
    t->running_ref = t;
    t->set_host(host, tid);
    place(*t);
    t->stage.store(Stage::Running, std::memory_order_release);   // the host's resume need not order memory
}

// The calling host thread is the game thread t from here on, until leave().
void enter(GuestThread& t) {
    t_this_thread = &t;
    log_set_thread_name(t.name.c_str());
    diag_register_thread(t.name.c_str(), &t.ctx, t.id);
}

void leave() {
    GuestThread* const t = t_this_thread;
    if (!t) return;
    diag_unregister_thread();                                    // first: no report may show the registers of a dead thread
    detail::mark_ended(*t);
    t_this_thread = nullptr;
    const auto last = std::move(t->running_ref);                 // goes here, not with the host thread, whose end runs no destructors
}

DWORD WINAPI run(void* arg) {
    GuestThread& t = *static_cast<GuestThread*>(arg);
    (void)t.stage.load(std::memory_order_acquire);               // pairs with set_running: what the starter set is visible now
    enter(t);
    dispatch_call(&t.ctx, t.entry);
    leave();
    return 0;
}

SIZE_T host_stack_bytes() {
    constexpr int64_t kDefaultMiB = 64;                          // translated code nests deeply on the host stack: less crashes
    const int64_t mib = config_get_int("threads", "host_stack_mb", kDefaultMiB);
    return static_cast<SIZE_T>(mib < 1 ? kDefaultMiB : mib) << 20;
}

GaugeHook g_list_gauge("kernel.threads", [] {
    ThreadList& l = list();
    std::lock_guard lk(l.mu);
    return static_cast<int64_t>(l.threads.size());
});

}  // namespace

GuestThread::~GuestThread() {
    if (void* const h = host_handle()) CloseHandle(h);
}

::Ctx* this_ctx() { return t_this_thread ? &t_this_thread->ctx : nullptr; }
const std::string* this_thread_name() { return t_this_thread ? &t_this_thread->name : nullptr; }

int32_t game_core_count() { return game::info().platform == game::Platform::Switch2 ? 6 : 3; }

uint32_t create_thread(const ThreadSpec& spec) {
    static std::atomic<uint64_t> next_id{kFirstId};
    const uint64_t id = next_id.fetch_add(1, std::memory_order_relaxed);
    const int32_t core = usable_core(spec.core);
    const auto t = std::make_shared<GuestThread>(id, spec.name.empty() ? "guest-" + std::to_string(id) : spec.name, spec.entry, spec.priority,
                                                 Cores{core, 1u << std::max(core, 0)});
    if (!set_registers(t->ctx, spec)) {
        NXLOG_E(kTag, "thread %s: no kernel memory for its thread-local storage", t->name.c_str());
        return 0;
    }
    const uint32_t handle = add_handle(t);
    if (!handle) {
        NXLOG_E(kTag, "thread %s: the handle table is full", t->name.c_str());
        return 0;
    }
    t->handle = handle;
    add_to_list(t);
    return handle;
}

uint32_t start_thread(uint32_t handle) {
    const auto t = object_as<GuestThread>(handle);
    if (!t) return kInvalidHandle;
    Stage stage = Stage::New;                                    // one exchange, so of two starts one wins, without a lock
    if (!t->stage.compare_exchange_strong(stage, Stage::Starting, std::memory_order_relaxed)) return kInvalidState;

    DWORD tid = 0;
    const HANDLE host = CreateThread(nullptr, host_stack_bytes(), run, t.get(), CREATE_SUSPENDED | STACK_SIZE_PARAM_IS_A_RESERVATION, &tid);
    if (!host) {
        NXLOG_E(kTag, "thread %s: the host gives no thread, error %lu", t->name.c_str(), static_cast<unsigned long>(GetLastError()));
        t->stage.store(Stage::New, std::memory_order_relaxed);
        return kOutOfResource;
    }
    set_running(t, host, tid);
    ResumeThread(host);
    return kOk;
}

void end_thread() {
    leave();
    ExitThread(0);
}

uint32_t adopt_main_thread(uint64_t stack_bytes, const char* name) {
    HANDLE host = nullptr;
    if (!DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &host, 0, FALSE, DUPLICATE_SAME_ACCESS)) {
        NXLOG_E(kTag, "main thread: no handle to the host thread, error %lu", static_cast<unsigned long>(GetLastError()));
        return 0;
    }
    const uint64_t stack = mem::alloc_kernel(stack_bytes, mem::kAllocGranularity);
    ThreadSpec spec{.stack_top = stack + stack_bytes, .priority = kMainPriority, .core = kMainCore, .name = name && *name ? name : "main"};
    const uint32_t handle = stack ? create_thread(spec) : 0;
    const auto t = object_as<GuestThread>(handle);
    if (!t) {
        NXLOG_E(kTag, "main thread: not made, with a stack of 0x%llx bytes", static_cast<unsigned long long>(stack_bytes));
        CloseHandle(host);
        return 0;
    }
    mem::map_record(stack, stack_bytes, mem::MapState::Stack, kReadWrite);
    set_running(t, host, GetCurrentThreadId());
    enter(*t);
    NXLOG_I(kTag, "main thread %s: handle 0x%x, stack 0x%llx to 0x%llx", t->name.c_str(), handle, static_cast<unsigned long long>(stack),
            static_cast<unsigned long long>(spec.stack_top));
    return handle;
}

void release_main_thread() { leave(); }

std::vector<std::shared_ptr<GuestThread>> all_threads() {
    ThreadList& l = list();
    std::lock_guard lk(l.mu);
    return l.threads;
}

size_t running_thread_count() {
    ThreadList& l = list();
    std::lock_guard lk(l.mu);
    return static_cast<size_t>(std::count_if(l.threads.begin(), l.threads.end(), [](const auto& t) {
        return t->stage.load(std::memory_order_relaxed) == Stage::Running;
    }));
}

bool set_thread_priority(GuestThread& t, int32_t priority) {
    if (priority < 0 || priority > 63) return false;
    t.priority.store(priority, std::memory_order_relaxed);
    place(t);
    return true;
}

bool set_thread_cores(GuestThread& t, int32_t preferred, uint64_t mask) {
    const int32_t count = game_core_count();
    if (count == 3 && (mask >> 3 & 1)) mask |= 1u << 2;           // Switch 1: the system's core stands for the last one here
    const uint32_t usable = static_cast<uint32_t>(mask) & ((1u << count) - 1);
    if (!usable) return false;
    preferred = usable_core(preferred);
    if (preferred < 0 || !(usable >> preferred & 1)) preferred = std::countr_zero(usable);
    t.cores.store({preferred, usable}, std::memory_order_relaxed);
    place(t);
    return true;
}

}  // namespace nxrt::kernel
