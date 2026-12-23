// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
// The game's kernel as the rest of the program sees it: result codes, the objects behind handles, the calling game thread's registers, and
// the calls that start, steer and stop the kernel part. Threads, waits, sleeps and the core model are internal to src/kernel
// (guest_thread.h, kernel_internal.h).
#pragma once
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>

#include "nxrt/abi.h"

namespace nxrt::kernel {

// ---- result codes ------------------------------------------------------------------------------------------------------------
// The module in the low 9 bits, the description above it (switchbrew "Error codes"). 0 is success.
constexpr uint32_t result_code(uint32_t module, uint32_t description) { return module | description << 9; }
constexpr uint32_t kernel_result(uint32_t description) { return result_code(1, description); }

constexpr uint32_t kOk = 0;
constexpr uint32_t kNotImplemented = kernel_result(33);
constexpr uint32_t kInvalidSize = kernel_result(101);
constexpr uint32_t kInvalidAddress = kernel_result(102);
constexpr uint32_t kOutOfResource = kernel_result(103);
constexpr uint32_t kOutOfMemory = kernel_result(104);
constexpr uint32_t kOutOfHandles = kernel_result(105);
constexpr uint32_t kInvalidMemoryState = kernel_result(106);
constexpr uint32_t kInvalidPermission = kernel_result(108);
constexpr uint32_t kInvalidPriority = kernel_result(112);
constexpr uint32_t kInvalidCoreId = kernel_result(113);
constexpr uint32_t kInvalidHandle = kernel_result(114);
constexpr uint32_t kInvalidPointer = kernel_result(115);
constexpr uint32_t kInvalidCombination = kernel_result(116);
constexpr uint32_t kTimedOut = kernel_result(117);
constexpr uint32_t kCancelled = kernel_result(118);
constexpr uint32_t kOutOfRange = kernel_result(119);
constexpr uint32_t kInvalidEnum = kernel_result(120);
constexpr uint32_t kSessionClosed = kernel_result(123);
constexpr uint32_t kInvalidState = kernel_result(125);
constexpr uint32_t kStandInAnswered = result_code(0x1D5, 0x5E5);   // ours: no service of the console gives it

// ---- objects behind handles --------------------------------------------------------------------------------------------------
enum class ObjectKind : uint8_t { Thread, Event, Session, SharedMemory, TransferMemory };

// Held by std::shared_ptr only. Every kind names itself in `kKind`, so a look-up by kind compares a number instead of asking the
// compiler's type tables.
class KernelObject {
public:
    explicit KernelObject(ObjectKind k) : kind(k) {}
    virtual ~KernelObject() = default;
    KernelObject(const KernelObject&) = delete;
    KernelObject& operator=(const KernelObject&) = delete;

    // Is a wait on this object over? Asked under the kernel lock: must neither lock nor block. "Not yet" for ever where nothing can come.
    virtual bool ready() const { return false; }

    const ObjectKind kind;
};

// Lets every thread that waits for objects look at them again. Call it after the change, never before.
void objects_changed();

// The state of an event. Handles and services share it; a service may keep it longer than any handle lives.
class EventFlag {
public:
    explicit EventFlag(bool up = false) : up_(up) {}
    void raise() {
        up_.store(true, std::memory_order_release);   // who sees the flag sees what was written before it
        objects_changed();                            // always: a waiter that has just looked would sleep on
    }
    // Whether it was up: of two threads that lower it at once, one hears yes. Acquire: what came before the raise it undoes is visible.
    bool lower() { return up_.exchange(false, std::memory_order_acquire); }
    bool is_up() const { return up_.load(std::memory_order_acquire); }

private:
    std::atomic<bool> up_;
};

// What a handle to an event refers to. The two handles of the console's pair are two of these on one flag.
class EventEnd final : public KernelObject {
public:
    static constexpr ObjectKind kKind = ObjectKind::Event;
    explicit EventEnd(std::shared_ptr<EventFlag> f) : KernelObject(kKind), flag(std::move(f)) {}
    bool ready() const override { return flag->is_up(); }

    const std::shared_ptr<EventFlag> flag;
};

class SharedMemory final : public KernelObject {
public:
    static constexpr ObjectKind kKind = ObjectKind::SharedMemory;
    SharedMemory(uint64_t home, uint64_t bytes) : KernelObject(kKind), size(bytes), address_(home) {}

    // Where the bytes live now: the game's view while there is one. Services ask at each access, without a lock.
    uint64_t address() const { return address_.load(std::memory_order_acquire); }
    void move_to(uint64_t address) { address_.store(address, std::memory_order_release); }   // after the bytes were copied there

    const uint64_t size;

private:
    std::atomic<uint64_t> address_;
};

class TransferMemory final : public KernelObject {
public:
    static constexpr ObjectKind kKind = ObjectKind::TransferMemory;
    TransferMemory(uint64_t address, uint64_t bytes) : KernelObject(kKind), addr(address), size(bytes) {}

    const uint64_t addr, size;   // as the game named them
};

// ---- handles (handles.cpp) ---------------------------------------------------------------------------------------------------
constexpr uint32_t kThisThread = 0xFFFF8000;      // the calling thread, without a handle of its own
constexpr uint32_t kThisProcess = 0xFFFF8001;
constexpr uint32_t kWaitersBit = 0x40000000;      // in the game's mutex words, next to the owner's handle

uint32_t add_handle(std::shared_ptr<KernelObject> object);   // 0: the table is full
std::shared_ptr<KernelObject> object_of(uint32_t handle);    // null: no such handle
void close_handle(uint32_t handle);
size_t open_handle_count();

// The object behind a handle when it is a T, else null.
template <class T>
std::shared_ptr<T> object_as(uint32_t handle) {
    auto object = object_of(handle);
    if (!object || object->kind != T::kKind) return nullptr;
    return std::static_pointer_cast<T>(std::move(object));
}

// ---- the calling game thread (thread.cpp) ------------------------------------------------------------------------------------
::Ctx* this_ctx();                         // its registers; null on a host thread that is no game thread
const std::string* this_thread_name();     // the same; the name never changes

// Makes the calling host thread the game's main thread, with a new stack of the size given. Its handle, or 0.
uint32_t adopt_main_thread(uint64_t stack_bytes, const char* name = nullptr);
void release_main_thread();                // it stops being a game thread; the host thread goes on
size_t running_thread_count();

// ---- start and end of the kernel part ----------------------------------------------------------------------------------------
// What the kernel asks of the layer above. Set once before the game runs; each may be missing.
struct ProcessQueries {
    uint64_t (*program_id)() = nullptr;
    uint64_t (*system_resource_size)() = nullptr;
    std::string (*state_report)() = nullptr;
};
void set_process_queries(const ProcessQueries& queries);     // svc_info.cpp

void install_spin_hint();                  // the game's WFE and YIELD give the processor away (busy_mutex.cpp)
void replace_busy_mutex();                 // the SDK's spin lock as host code that yields (busy_mutex.cpp)
void start_starvation_guard();             // starvation_guard.cpp
void stop_starvation_guard();
void set_process_priority(bool interactive);                 // [sched] priority_class; interactive: a person is playing (sched.cpp)

// While the host thread named waits in a kernel call or a long sleep, it runs fn about every 10 ms, without a lock. (0, null) ends it.
void set_wait_hook(uint32_t host_tid, void (*fn)());         // kernel_sync.cpp

}  // namespace nxrt::kernel
