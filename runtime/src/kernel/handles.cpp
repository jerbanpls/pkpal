// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
// The handle table: the numbers the game holds for kernel objects. Every service request and most event calls look a number up, from many
// threads at once, so the table is cut into shards with a reader-writer lock each. Numbers are given out in sequence: neighbours land in
// different shards, and threads that use different handles rarely touch the same lock.
#include <windows.h>

#include <array>
#include <atomic>
#include <mutex>
#include <shared_mutex>
#include <unordered_map>

#include "guest_thread.h"
#include "nxrt/gauge.h"
#include "nxrt/kernel.h"

namespace nxrt::kernel {
namespace {

constexpr uint32_t kFirstHandle = 0x10000;
constexpr uint32_t kEndHandle = kWaitersBit;   // that bit marks waiters in a mutex word that holds a handle
constexpr size_t kMaxHandles = 0x3000;
constexpr size_t kShards = 64;

// SRWLOCK for the standard lock guards.
class RwLock {
public:
    void lock() { AcquireSRWLockExclusive(&l_); }
    void unlock() { ReleaseSRWLockExclusive(&l_); }
    void lock_shared() { AcquireSRWLockShared(&l_); }
    void unlock_shared() { ReleaseSRWLockShared(&l_); }

private:
    SRWLOCK l_ = SRWLOCK_INIT;
};

struct alignas(64) Shard {
    RwLock lock;
    std::unordered_map<uint32_t, std::shared_ptr<KernelObject>> objects;
};

// Never destroyed: game threads may still use handles while the program's statics go.
auto& g_shards = *new std::array<Shard, kShards>;
std::atomic<size_t> g_count{0};                    // entries, with the ones being added
std::atomic<uint32_t> g_next{kFirstHandle};

Shard& shard_of(uint32_t h) { return g_shards[h % kShards]; }

bool take_place() {
    size_t n = g_count.load(std::memory_order_relaxed);
    do {
        if (n >= kMaxHandles) return false;
    } while (!g_count.compare_exchange_weak(n, n + 1, std::memory_order_relaxed));
    return true;
}

uint32_t next_number() {
    uint32_t h = g_next.load(std::memory_order_relaxed);
    while (!g_next.compare_exchange_weak(h, h + 1 == kEndHandle ? kFirstHandle : h + 1, std::memory_order_relaxed)) {}
    return h;
}

struct TypeGauge {
    const char* name;
    ObjectKind type;
};
constexpr TypeGauge kTypeGauges[] = {
    {"kernel.obj_thread", ObjectKind::Thread},
    {"kernel.obj_event", ObjectKind::Event},
    {"kernel.obj_session", ObjectKind::Session},
    {"kernel.obj_shared_mem", ObjectKind::SharedMemory},
    {"kernel.obj_transfer_mem", ObjectKind::TransferMemory},
};

int64_t count_of(ObjectKind type) {
    int64_t n = 0;
    for (Shard& s : g_shards) {
        std::shared_lock lk(s.lock);
        for (const auto& [number, object] : s.objects) n += object->kind == type;
    }
    return n;
}

struct Gauges {
    Gauges() {
        gauge_register("kernel.handles", [] { return static_cast<int64_t>(open_handle_count()); });
        for (const TypeGauge& g : kTypeGauges) gauge_register(g.name, [type = g.type] { return count_of(type); });
    }
    ~Gauges() {
        gauge_unregister("kernel.handles");
        for (const TypeGauge& g : kTypeGauges) gauge_unregister(g.name);
    }
} g_gauges;

}  // namespace

uint32_t add_handle(std::shared_ptr<KernelObject> o) {
    if (!take_place()) return 0;
    for (;;) {   // more than one round only after the numbers started over: a number still in use is passed over
        const uint32_t h = next_number();
        Shard& s = shard_of(h);
        std::lock_guard lk(s.lock);
        if (s.objects.try_emplace(h, std::move(o)).second) return h;   // `o` is moved from only when the number was free
    }
}

std::shared_ptr<KernelObject> object_of(uint32_t h) {
    if (h == kThisThread) {
        GuestThread* t = this_thread();
        return t ? t->weak_from_this().lock() : nullptr;
    }
    Shard& s = shard_of(h);
    std::shared_lock lk(s.lock);
    const auto it = s.objects.find(h);
    return it != s.objects.end() ? it->second : nullptr;
}

void close_handle(uint32_t h) {
    Shard& s = shard_of(h);
    decltype(s.objects)::node_type closed;   // goes after the lock: the end of an object may close or add handles
    {
        std::lock_guard lk(s.lock);
        closed = s.objects.extract(h);
    }
    if (closed) g_count.fetch_sub(1, std::memory_order_relaxed);
}

size_t open_handle_count() { return g_count.load(std::memory_order_relaxed); }

}  // namespace nxrt::kernel
