// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
// Internal to src/kernel: the waits, the sleeps and the core model, as its files use them of each other.
#pragma once
#include <cstdint>
#include <string>

#include "guest_thread.h"
#include "nxrt/kernel.h"

namespace nxrt::kernel {

// ---- waits (kernel_sync.cpp) ---------------------------------------------------------------------------------------------------
// Each is one kernel call and gives its result code. timeout_ns below 0: for ever.
uint32_t lock_mutex(uint32_t owner_handle, uint64_t mutex, uint32_t tag);                             // ArbitrateLock
uint32_t unlock_mutex(uint64_t mutex);                                                                // ArbitrateUnlock
uint32_t wait_condition(uint64_t mutex, uint64_t key, uint32_t tag, int64_t timeout_ns);              // WaitProcessWideKeyAtomic
uint32_t signal_condition(uint64_t key, int32_t count);                                               // SignalProcessWideKey
uint32_t wait_address(uint64_t addr, uint32_t arb_type, int32_t value, int64_t timeout_ns);           // WaitForAddress
uint32_t signal_address(uint64_t addr, uint32_t signal_type, int32_t value, int32_t count);           // SignalToAddress
uint32_t wait_objects(const uint32_t* handles, int32_t count, int64_t timeout_ns, int32_t* index_out);   // WaitSynchronization
uint32_t cancel_object_wait(uint32_t thread_handle);                                                  // CancelSynchronization
std::string waiting_threads_report();      // never blocks: for the freeze dump

namespace detail {
void mark_ended(GuestThread& t);           // under the kernel lock, and wakes who waits for the thread
void (*wait_hook_here())();                // the set_wait_hook function when the calling thread is the one it names, else null
}  // namespace detail

// ---- sleeps (time.cpp) ---------------------------------------------------------------------------------------------------------
void sleep_for(int64_t ns);                // SleepThread with a span

// ---- the core model (sched.cpp) ------------------------------------------------------------------------------------------------
// Which host processors stand for the console's cores. Settled at the first question, then the same for the whole run.
struct CoreModel {
    bool active = false;                   // off, or too few host processors: the host places threads as it likes
    bool soft = false;                     // a core is only the preferred processor; threads may run on the whole pool
    int cores = 3;
    uint64_t host_masks[6] = {};           // the processor of each core
    uint64_t pool = 0;                     // every processor a game thread may use
};
CoreModel core_model();
int host_priority(int game_priority);      // THREAD_PRIORITY_*
void place_thread(GuestThread& t);         // gives its priority and cores to the host thread; nothing when there is none yet
int this_core();                           // the console core the caller runs on
void give_way();                           // hands the processor to another ready thread

// ---- what the layer above said (svc_info.cpp) ----------------------------------------------------------------------------------
namespace detail {
const ProcessQueries& process_queries();
std::string process_state_text();          // the state report, or a note that there is none
}  // namespace detail

}  // namespace nxrt::kernel
