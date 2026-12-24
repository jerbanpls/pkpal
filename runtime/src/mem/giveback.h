// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
// Memory of the private heap that the game does not need just now goes back to the system (Linux and Android). A background thread
// walks the resident part of the heap in short slices, 64 KiB block by block; the steps themselves are src/os/os_posix_blocks.h.
//  * [memory] zero_giveback (off by default): a block that held only zeros for two laps in a row is dropped. It stays committed and reads
//    zeros, and a later write gets a fresh page from the kernel with no fault of ours.
//  * [memory] idle_pack_mb (0, off, by default): a block is hidden, and packed into a store of at most that size when nobody touched it
//    for a few laps. A touch brings it back.
// The guest sees the same bytes at every moment, so neither the write tracker nor the pool copies are told.
//
// While a block is read-only for its step, or hidden, or packed:
//  * a CPU access faults; settle() makes the block accessible (or waits for the step) and the access runs again;
//  * an access by the operating system would fail instead of faulting: OsWriteScope and OsReadScope (nxrt/write_watch.h) publish their
//    range, then call fence(). A step that began before is over by then, and a later one sees the range and leaves the block alone.
// A section heap is left out: another view of a page could write it without a fault, and MADV_DONTNEED frees nothing there.
#pragma once
#include <cstdint>

namespace nxrt::mem::giveback {

void start(uint64_t base, uint64_t size);   // heap_create: a private heap at [base, base + size). Does nothing unless a setting is on
void stop();                                // memory shutdown, before the heap is released: ends the thread, every block is back
// Any thread: every block of [p, p + n), a range published before this call, is accessible and stays so.
void fence(const void* p, uint64_t n);
// A fault handler, before it takes the fault at addr for its own: true when the access can run again.
bool settle(uint64_t addr, uint64_t access);   // access: kFaultAccess... of the POSIX shim; not read elsewhere
// Any thread: something outside the CPU keeps the pages themselves (a pool imported by host pointer): no block is dropped from now on.
void pages_pinned();

}  // namespace nxrt::mem::giveback
