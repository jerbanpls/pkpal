// SPDX-License-Identifier: GPL-3.0-or-later
// Lazy heap commit (memory.cpp's heap section only; for memory.cpp and write_watch.cpp). A guest heap that is committed whole at
// SetHeapSize charges the system commit with its full size (10+ GiB for a Switch 2 title) although the game touches about half of it.
// A process that renders nothing (a server: [boot] gfx = null) can afford a fault per first touch: with [memory] lazy_commit = auto
// (the default: only with gfx = null) or on (also with a GPU), Windows only, heap_commit only marks the pages, and a vectored exception
// handler commits a page's 64 KiB block on the first access to it. Normal play never turns it on: a GPU imports guest pages into Vulkan
// (they must be committed: the pool import commits its range first, mem::heap_materialize) and arms write watches on them (arm()
// commits its range first); `on` is for running a second process beside a server on one PC.
//
// What the operating system touches does not fault: a ReadFile into guest memory fails on a page that is not committed. Every host call
// that reads or writes guest memory already goes through write_watch.h's before_os_write / before_os_read (or their scopes): those
// commit the range first (materialize). Alias views (heap_alias) and private views commit their range when they are made, so a fault is
// only ever taken in the primary view.
#pragma once
#include <cstdint>

namespace nxrt::mem::lazy {

// Decides the mode once, for a heap section of `pages` 4 KiB pages at `base` (heap_create). True: lazy commit is on (logged).
bool start(uint64_t base, uint64_t pages);
void stop();   // memory shutdown: off, bitmaps freed (the handler stays registered and ignores everything)
bool on();     // any thread, cheap

// heap_commit, page indices [p0, p1): `mark` makes pages that were never committed lazy (committed for the guest, nothing charged);
// `host` says whether page p was ever committed for real (then heap_commit commits it as before, which also makes it read-write).
void mark(uint64_t p0, uint64_t p1);
bool lazy(uint64_t p);
bool host(uint64_t p);
void set_host(uint64_t p0, uint64_t p1);
// heap_decommit: lazy pages of [p0, p1) go back to "not committed" (no host page to protect). Returns how many there were.
uint64_t forget(uint64_t p0, uint64_t p1);

// Commits every lazy page of [p0, p1) for real (read-write). False when the host refused (logged; the commit limit).
bool materialize_pages(uint64_t p0, uint64_t p1);
// The same for any address range: only the part in the heap's primary view counts. Any thread; cheap when lazy commit is off.
void materialize(const void* p, uint64_t n);

}  // namespace nxrt::mem::lazy
