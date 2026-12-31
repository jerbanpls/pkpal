// SPDX-License-Identifier: GPL-3.0-or-later
// os_posix_mem.cpp: the POSIX side of src/os/nx_os.h -- VirtualAlloc/Free/Protect/Query and section objects.
//
// This is the one part of the shim that is not a rename. The guest address space is an identity map, so the runtime
// reserves exact addresses, commits and decommits inside a reservation at guest granularity (4 KiB, mem::kPage), and
// maps several views of one pagefile section so that the heap, the NVN memory pools and MapMemory aliases share pages
// (include/nxrt/memory.h). Three facts shape the implementation:
//
//   1. The host page is 16 KiB on Apple Silicon, the guest page is 4 KiB. mprotect() only takes 16 KiB-aligned ranges,
//      so a protection change is applied to the union of every guest page in the touched host pages: if one 4 KiB
//      sub-page needs to be writable, the whole 16 KiB host page is. The guest-level state stays 4 KiB accurate in the
//      table below, which is what VirtualQuery reports and what write_watch.cpp reasons about; only the host-level
//      guard is coarser. A write watch therefore arms 16 KiB at a time on macOS and takes more spurious faults, but it
//      still catches every write.
//   2. Guest code is never executed (the loader's only caller of Prot::RX is the ELF segment
//      mapper). PAGE_EXECUTE* therefore maps to plain read/write, which keeps the whole port clear of MAP_JIT and the
//      allow-jit entitlement on arm64.
//   3. A section is a POSIX shared memory object: ftruncate gives SEC_RESERVE semantics for free (pages are charged on
//      first touch, not at creation) and mmap(MAP_SHARED) gives every view the same pages, which is what
//      MapViewOfFileEx must do.
#include "nx_os_internal.h"
#include "os_posix_blocks.h"
#include "os_posix_mem.h"

#if !defined(_WIN32)

#include "nxrt/config.h"
#include "nxrt/log.h"
#include "nxrt/memory.h"
#include "nxrt/notices.h"
#include "nxrt/platform_facts.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>


#if defined(__APPLE__)
#include <mach-o/dyld.h>
#include <mach-o/loader.h>
#include <mach/mach.h>
#include <mach/mach_vm.h>
#endif

#include <algorithm>
#include <atomic>
#include <mutex>
#include <string>
#include <vector>

using namespace nxos;

namespace nxos {

struct SectionObj : Obj {
    int fd = -1;
    uint64_t size = 0;
    std::string name;
    // Android, a section in a file ([memory] section_dir): these byte ranges [first, second) are in busy_fd (a memfd) in every view
    int busy_fd = -1;
    std::vector<std::pair<uint64_t, uint64_t>> busy;
    explicit SectionObj() : Obj(Kind::Section) {}
    ~SectionObj() override {
        if (fd >= 0) ::close(fd);
        if (busy_fd >= 0) ::close(busy_fd);
#if !defined(__ANDROID__)   // a memfd has no name (CreateFileMappingW)
        if (!name.empty()) ::shm_unlink(name.c_str());
#endif
    }
};

}  // namespace nxos

namespace {

// ---- host page geometry ------------------------------------------------------------------------------------------
size_t host_page() {
    static const size_t p = [] {
        long v = sysconf(_SC_PAGESIZE);
        return v > 0 ? static_cast<size_t>(v) : 4096u;
    }();
    return p;
}

uintptr_t round_down(uintptr_t a) { return a & ~(static_cast<uintptr_t>(host_page()) - 1); }
uintptr_t round_up(uintptr_t a) { return round_down(a + host_page() - 1); }

// ---- region table ------------------------------------------------------------------------------------------------
// Guest-granular bookkeeping for everything VirtualAlloc made or a section view mapped. Sorted by base, non-overlapping.
struct Region {
    uintptr_t base = 0;
    uintptr_t size = 0;
    uintptr_t alloc_base = 0;   // base of the allocation this entry came from (VirtualAlloc / MapViewOfFile); 0 = its own
    DWORD state = MEM_FREE;   // MEM_RESERVE or MEM_COMMIT
    DWORD protect = PAGE_NOACCESS;
    bool own_mapping = false;   // mmap'd by us: MEM_RELEASE munmaps it
    bool section_view = false;
    uint64_t section_off = 0;
    SectionObj* section = nullptr;   // retained while the view exists
};

std::mutex g_reg_mu;
std::vector<Region> g_regions;   // sorted by base

int region_find(uintptr_t a) {
    // Binary search for the region containing `a`.
    size_t lo = 0, hi = g_regions.size();
    while (lo < hi) {
        const size_t mid = (lo + hi) / 2;
        if (g_regions[mid].base + g_regions[mid].size <= a) lo = mid + 1;
        else hi = mid;
    }
    if (lo < g_regions.size() && g_regions[lo].base <= a) return static_cast<int>(lo);
    return -1;
}

void region_insert(const Region& r) {
    size_t i = 0;
    while (i < g_regions.size() && g_regions[i].base < r.base) ++i;
    g_regions.insert(g_regions.begin() + static_cast<std::ptrdiff_t>(i), r);
}

// Splits the region containing `a` so that a region boundary lands exactly on `a`. Returns the index of the region
// that starts at `a`, or -1.
int region_split_at(uintptr_t a) {
    const int i = region_find(a);
    if (i < 0) return -1;
    Region& r = g_regions[static_cast<size_t>(i)];
    if (r.base == a) return i;
    Region tail = r;
    tail.base = a;
    tail.size = r.base + r.size - a;
    if (tail.section_view) {
        tail.section_off = r.section_off + (a - r.base);
        if (tail.section) retain(tail.section);
    }
    r.size = a - r.base;
    g_regions.insert(g_regions.begin() + i + 1, tail);
    return i + 1;
}

uintptr_t region_alloc(const Region& r) { return r.alloc_base ? r.alloc_base : r.base; }

// The entries of one allocation: a contiguous, sorted range (a region only splits into neighbours). Sets [first, last).
bool region_alloc_range(uintptr_t alloc, size_t* first, size_t* last) {
    bool found = false;
    for (size_t k = 0; k < g_regions.size(); ++k) {
        if (region_alloc(g_regions[k]) != alloc) continue;
        if (!found) {
            *first = k;
            found = true;
        }
        *last = k + 1;
    }
    return found;
}

// Merges the neighbours in [first, last] that describe the same thing now: one state, one protection, one mapping, one section
// slice. Splitting a region at both ends of every protect call otherwise leaves one entry per call behind, and every later call
// walks the table: the write tracker arms and disarms the same pages thousands of times a second. The caller holds g_reg_mu.
//
// `last` is region_split_at()'s answer for the end of the range, which is -1 when the range runs past the final region; the
// merge then walks to the end of the table. The region before `first` is considered too: restoring the protection a page
// already had splits it off and leaves the entry before it describing the same thing, so a repeated arm/disarm of the same
// pages would otherwise leave one entry per page.
void region_coalesce(size_t first, int last) {
    if (g_regions.size() < 2) return;
    const size_t end = last < 0 ? g_regions.size() : static_cast<size_t>(last);
    for (size_t i = first > 0 ? first - 1 : 0; i < end && i + 1 < g_regions.size();) {
        Region& x = g_regions[i];
        const Region& y = g_regions[i + 1];
        // Two allocations that happen to sit next to each other with the same state are not one region: merging them makes
        // VirtualFree/UnmapViewOfFile of the second fail and releasing the first unmap both, which is guest memory still in
        // use (issue 581: garbage vertices, a giant triangle through the scene).
        const bool same = x.base + x.size == y.base && region_alloc(x) == region_alloc(y) && x.state == y.state && x.protect == y.protect &&
                          x.own_mapping == y.own_mapping && x.section_view == y.section_view && x.section == y.section &&
                          (!x.section_view || x.section_off + x.size == y.section_off);
        if (!same) {
            ++i;
            continue;
        }
        if (y.section_view && y.section) release(y.section);   // the merged entry keeps x's reference
        x.size += y.size;
        g_regions.erase(g_regions.begin() + static_cast<std::ptrdiff_t>(i + 1));
    }
}

// ---- protection translation -------------------------------------------------------------------------------------
// PAGE_EXECUTE* loses PROT_EXEC: guest code is never executed (D7), and an executable anonymous mapping on arm64
// macOS needs MAP_JIT plus the allow-jit entitlement.
int prot_of(DWORD protect) {
    const DWORD p = protect & 0xFF;
    switch (p) {
        case PAGE_READONLY: return PROT_READ;
        case PAGE_READWRITE: return PROT_READ | PROT_WRITE;
        case PAGE_WRITECOPY: return PROT_READ | PROT_WRITE;
        case PAGE_EXECUTE: return PROT_READ;
        case PAGE_EXECUTE_READ: return PROT_READ;
        case PAGE_EXECUTE_READWRITE: return PROT_READ | PROT_WRITE;
        case PAGE_EXECUTE_WRITECOPY: return PROT_READ | PROT_WRITE;
        case PAGE_NOACCESS:
        default: return PROT_NONE;
    }
}

DWORD protect_of_posix(int prot, bool writable_copy) {
    const bool r = (prot & PROT_READ) != 0, w = (prot & PROT_WRITE) != 0;
    if (w) return writable_copy ? PAGE_WRITECOPY : PAGE_READWRITE;
    if (r) return PAGE_READONLY;
    return PAGE_NOACCESS;
}

// The host protection of one host page: the union (most permissive) of the committed guest pages inside it. A 4 KiB guest
// page cannot get a protection of its own on a 16 KiB host page, and applying guest runs one by one lets a later
// read-only run take write access away from a page that is read-write in the guest: on macOS that write dies with SIGBUS
// (a protection fault, not a segfault), which is how the first sdk bring-up failed. The caller holds g_reg_mu.
//
// *i is where the walk left off: the first region that can still overlap a later page. Both lists are sorted, so a range is
// read in one forward pass over the table rather than once per page (the old form scanned every region for every page, and
// write tracking applies a range thousands of times a second).
int host_page_protect(uintptr_t h, size_t* i) {
    const uintptr_t end = h + host_page();
    int p = PROT_NONE;
    for (size_t k = *i; k < g_regions.size(); ++k) {
        const Region& r = g_regions[k];
        if (r.base >= end) break;
        if (r.base + r.size <= h) continue;
        if (r.state == MEM_COMMIT) p |= prot_of(r.protect);
    }
    while (*i < g_regions.size() && g_regions[*i].base + g_regions[*i].size <= h) ++*i;
    return p;
}

// Applies the guest-granular table to the host pages covering [base, base+size). Call after the table was updated; the
// pages outside [base, base+size) that share a host page with it are recomputed too. The caller holds g_reg_mu.
//
// One mprotect per run of pages that end up with the same protection, not one per page. This is the hot path of the write
// tracker: arming a 10 MiB pool-copy range used to be 2,560 syscalls, each splitting a VMA and flushing the TLB of every
// thread, and it cost 32 ms of a frame on a Steam Deck (a report against the native Linux build). A run is now one call.
bool apply_host_protect(uintptr_t base, uintptr_t size) {
    if (size == 0) return true;
    const uintptr_t page = host_page();
    const uintptr_t a = round_down(base), b = round_up(base + size);
    size_t i = 0;
    while (i < g_regions.size() && g_regions[i].base + g_regions[i].size <= a) ++i;
    uintptr_t run = a;
    int run_prot = host_page_protect(a, &i);
    for (uintptr_t h = a + page; h < b; h += page) {
        const int p = host_page_protect(h, &i);
        if (p == run_prot) continue;
        if (::mprotect(reinterpret_cast<void*>(run), h - run, run_prot) != 0) return false;
        run = h;
        run_prot = p;
    }
    return ::mprotect(reinterpret_cast<void*>(run), b - run, run_prot) == 0;
}

// ---- the free/occupied question for a fixed reservation -----------------------------------------------------------
// Reserve [base, base+size) at exactly that address, or fail. mach_vm_allocate with VM_FLAGS_FIXED refuses an occupied
// range and honours the address; mmap with a hint does neither on macOS (it ignores the hint over most of the address
// space and answers with its own preferred spot), so the hint-and-verify form could never serve the guest's map region
// below the layout -- every svcMapSharedMemory there failed with "not free" even on empty memory.
bool reserve_exact(uintptr_t base, uintptr_t size) {
#if defined(__APPLE__)
    mach_vm_address_t a = base;
    if (mach_vm_allocate(mach_task_self(), &a, size, VM_FLAGS_FIXED) != KERN_SUCCESS) return false;
    if (a != base) {   // cannot happen with VM_FLAGS_FIXED; the check keeps the contract explicit
        mach_vm_deallocate(mach_task_self(), a, size);
        return false;
    }
    mach_vm_protect(mach_task_self(), base, size, FALSE, VM_PROT_NONE);
    return true;
#else
    void* p = ::mmap(reinterpret_cast<void*>(base), size, PROT_NONE,
                     MAP_PRIVATE | MAP_ANON | MAP_NORESERVE | MAP_FIXED_NOREPLACE, -1, 0);
    if (p == MAP_FAILED) return false;
    if (reinterpret_cast<uintptr_t>(p) != base) {
        ::munmap(p, size);
        return false;
    }
    return true;
#endif
}

// ---- the executable's __GUEST segment (cmake/guest_segment.py) ------------------------------------------------------
// The kernel maps the main executable's segments at exec, before dyld and libSystem run, so a zero-fill __GUEST segment is
// the only way to own the guest address space before libmalloc's xzone allocator reserves ~24 GiB at random addresses in
// 0x7000000000-0x8000000000, the canonical guest range (mem::kCanonicalBase). The segment is PROT_NONE and the runtime
// replaces parts of it with MAP_FIXED; that is safe because nothing else lives there. dyld slides the image, so the range is
// shifted by the image's slide.
struct GuestRange {
    uintptr_t lo = 0, hi = 0;
};

GuestRange guest_range() {
#if defined(__APPLE__)
    static const GuestRange r = [] {
        GuestRange g;
        const mach_header_64* h = reinterpret_cast<const mach_header_64*>(_dyld_get_image_header(0));
        if (!h || h->magic != MH_MAGIC_64) return g;
        const intptr_t slide = _dyld_get_image_vmaddr_slide(0);
        const uint8_t* p = reinterpret_cast<const uint8_t*>(h) + sizeof(mach_header_64);
        for (uint32_t i = 0; i < h->ncmds; ++i) {
            const load_command* lc = reinterpret_cast<const load_command*>(p);
            if (lc->cmd == LC_SEGMENT_64) {
                const segment_command_64* s = reinterpret_cast<const segment_command_64*>(p);
                if (std::memcmp(s->segname, "__GUEST", 7) == 0 && s->segname[7] == 0) {
                    g.lo = static_cast<uintptr_t>(s->vmaddr + slide);
                    g.hi = static_cast<uintptr_t>(s->vmaddr + s->vmsize + slide);
                    return g;
                }
            }
            p += lc->cmdsize;
        }
        return g;
    }();
    return r;
#elif defined(__ANDROID__)
    // Android: the runtime reserves the whole layout itself, once, on the first question (mem::init's first fixed reservation,
    // before SDL video, the Vulkan driver or the game library's modules map anything): [kGuestBase, kLayoutEnd) is free in an app
    // process (ART's heaps end under 4 GiB, other mappings grow down from 0x7f..), but a later allocation without an address could
    // land in it, which a region-by-region reservation would only notice when that region fails. PROT_NONE and MAP_NORESERVE: no
    // memory is charged. Inside it VirtualAlloc and MapViewOfFileEx replace the placeholder with MAP_FIXED after the shim's own
    // overlap check, as on macOS.
    static const GuestRange r = [] {
        GuestRange g;
        void* const want = reinterpret_cast<void*>(nxrt::mem::kGuestBase);
        void* p = ::mmap(want, nxrt::mem::kLayoutSize, PROT_NONE, MAP_PRIVATE | MAP_ANON | MAP_NORESERVE | MAP_FIXED_NOREPLACE, -1, 0);
        if (p == want) {
            g.lo = static_cast<uintptr_t>(nxrt::mem::kGuestBase);
            g.hi = static_cast<uintptr_t>(nxrt::mem::kLayoutEnd);
        } else if (p != MAP_FAILED) {
            ::munmap(p, nxrt::mem::kLayoutSize);   // a kernel without MAP_FIXED_NOREPLACE took it as a hint
        }
        return g;
    }();
    return r;
#else
    return {};
#endif
}

// True when [base, base+size) lies inside the __GUEST segment.
bool in_guest_range(uintptr_t base, uintptr_t size) {
    const GuestRange g = guest_range();
    return g.lo != 0 && base >= g.lo && size <= g.hi - base;
}

// Any region the shim already owns that intersects [base, base+size)? (The caller holds g_reg_mu.)
bool region_overlaps(uintptr_t base, uintptr_t size) {
    for (const Region& r : g_regions) {
        if (r.base >= base + size) break;
        if (r.base + r.size > base) return true;
    }
    return false;
}

}  // namespace

bool nxos_guest_reservation(uint64_t* start, uint64_t* end) {
    const GuestRange g = guest_range();
    if (start) *start = g.lo;
    if (end) *end = g.hi;
    return g.lo != 0;
}

// ==================================================================================================================
// VirtualAlloc / VirtualFree / VirtualProtect / VirtualQuery
// ==================================================================================================================
LPVOID VirtualAlloc(LPVOID addr, SIZE_T size, DWORD type, DWORD protect) {
    if (size == 0) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return nullptr;
    }
    const uintptr_t want = reinterpret_cast<uintptr_t>(addr);
    const uintptr_t bytes = static_cast<uintptr_t>(size);
    std::lock_guard<std::mutex> guard(g_reg_mu);

    if (type & MEM_RESERVE) {
        // MEM_RESERVE | MEM_COMMIT reserves and commits in one call, as the Windows API does. Handling only the reservation
        // left the pages PROT_NONE (state MEM_RESERVE, protect as asked), so the first store faulted: [prof] trace's event
        // array is the one caller in the tree and it crashed on its first event (nxrt::ft::event).
        const bool also_commit = (type & MEM_COMMIT) != 0;
        if (want == 0) {
            void* p = ::mmap(nullptr, bytes, also_commit ? prot_of(protect) : PROT_NONE,
                             MAP_PRIVATE | MAP_ANON | MAP_NORESERVE, -1, 0);
            if (p == MAP_FAILED) {
                SetLastError(ERROR_NOT_ENOUGH_MEMORY);
                return nullptr;
            }
            Region r;
            r.base = reinterpret_cast<uintptr_t>(p);
            r.size = bytes;
            r.state = also_commit ? MEM_COMMIT : MEM_RESERVE;
            r.protect = protect;
            r.own_mapping = true;
                        r.alloc_base = r.base;
            region_insert(r);
            return p;
        }
        // Inside the executable's __GUEST segment the range is already mapped PROT_NONE by the kernel, so it is ours to
        // replace: MAP_FIXED. Everywhere else reserve_exact() gets the exact address or fails.
        const bool guest = in_guest_range(want, bytes);
        if (region_overlaps(want, bytes)) {
            SetLastError(ERROR_INVALID_ADDRESS);
            return nullptr;
        }
        if (guest) {
            void* p = ::mmap(reinterpret_cast<void*>(want), bytes, also_commit ? prot_of(protect) : PROT_NONE,
                             MAP_PRIVATE | MAP_ANON | MAP_NORESERVE | MAP_FIXED, -1, 0);
            if (p == MAP_FAILED || reinterpret_cast<uintptr_t>(p) != want) {
                if (p != MAP_FAILED) ::munmap(p, bytes);
                SetLastError(ERROR_NOT_ENOUGH_MEMORY);
                return nullptr;
            }
        } else if (!reserve_exact(want, bytes)) {
            SetLastError(ERROR_NOT_ENOUGH_MEMORY);
            return nullptr;
        } else if (also_commit) {
            ::mprotect(reinterpret_cast<void*>(want), bytes, prot_of(protect));
        }
        Region r;
        r.base = want;
        r.size = bytes;
        r.state = also_commit ? MEM_COMMIT : MEM_RESERVE;
        r.protect = protect;
        r.own_mapping = true;
                r.alloc_base = r.base;
        region_insert(r);
        return reinterpret_cast<LPVOID>(want);
    }

    if (type & MEM_COMMIT) {
        if (want == 0) {
            void* p = ::mmap(nullptr, bytes, prot_of(protect), MAP_PRIVATE | MAP_ANON | MAP_NORESERVE, -1, 0);
            if (p == MAP_FAILED) {
                SetLastError(ERROR_NOT_ENOUGH_MEMORY);
                return nullptr;
            }
            Region r;
            r.base = reinterpret_cast<uintptr_t>(p);
            r.size = bytes;
            r.state = MEM_COMMIT;
            r.protect = protect;
            r.own_mapping = true;
                        r.alloc_base = r.base;
            region_insert(r);
            return p;
        }
        nxos_blocks_show(want, bytes);
        const int i = region_find(want);
        uintptr_t covered = want;   // the range may span entries of one allocation in different states, as on Windows
        for (size_t k = static_cast<size_t>(i); i >= 0 && k < g_regions.size() && covered < want + bytes && g_regions[k].base <= covered &&
                                                region_alloc(g_regions[k]) == region_alloc(g_regions[static_cast<size_t>(i)]); ++k)
            covered = g_regions[k].base + g_regions[k].size;
        if (i < 0 || covered < want + bytes) {
            SetLastError(ERROR_INVALID_ADDRESS);
            return nullptr;
        }
        // Mark [want, want+bytes) committed. A section view is already mapped (its pages read as zeros until touched),
        // so committing only applies the protection; a plain reservation needs the mprotect as well.
        const int lo = region_split_at(want);
        const int hi = region_split_at(want + bytes);
        for (int k = lo; k >= 0 && k < static_cast<int>(g_regions.size()); ++k) {
            Region& r = g_regions[static_cast<size_t>(k)];
            if (r.base >= want + bytes) break;
            r.state = MEM_COMMIT;   // committed pages get the protection too, as on Windows
            r.protect = protect;
        }
        if (lo >= 0) region_coalesce(static_cast<size_t>(lo), hi);
        if (!apply_host_protect(want, bytes)) {
            SetLastError(ERROR_NOT_ENOUGH_MEMORY);
            return nullptr;
        }
        return reinterpret_cast<LPVOID>(want);
    }

    SetLastError(ERROR_INVALID_PARAMETER);
    return nullptr;
}

LPVOID VirtualAllocEx(HANDLE, LPVOID addr, SIZE_T size, DWORD type, DWORD protect) {
    return VirtualAlloc(addr, size, type, protect);
}

BOOL VirtualFree(LPVOID addr, SIZE_T size, DWORD type) {
    const uintptr_t a = reinterpret_cast<uintptr_t>(addr);
    if (a == 0) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    std::lock_guard<std::mutex> guard(g_reg_mu);
    if (type & MEM_DECOMMIT) nxos_blocks_show(a, size);
    const int i = region_find(a);
    if (i < 0) {
        SetLastError(ERROR_INVALID_ADDRESS);
        return FALSE;
    }
    Region& r = g_regions[static_cast<size_t>(i)];
    if (r.base != a && !(type & MEM_DECOMMIT)) {
        // Only the first page of a region can be released.
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }

    if (type & MEM_RELEASE) {
        // The whole allocation goes, not only the entry the caller named: a VirtualProtect splits an allocation into several
        // entries, and releasing just the first one left the rest mapped (an old leak, and with the merge above, guest memory
        // that is still in use).
        const uintptr_t alloc = region_alloc(r);
        size_t first = static_cast<size_t>(i), last = first + 1;
        region_alloc_range(alloc, &first, &last);
        uintptr_t total = 0;
        for (size_t k = first; k < last; ++k) total += g_regions[k].size;
        // Reservations come from mmap (the __GUEST segment, anonymous) or mach_vm_allocate (an exact address anywhere
        // else); a VM-level deallocation releases both. A section view is a file mapping, which munmap releases.
#if defined(__APPLE__)
        if (r.own_mapping) mach_vm_deallocate(mach_task_self(), alloc, total);
        else ::munmap(reinterpret_cast<void*>(alloc), total);
#else
        ::munmap(reinterpret_cast<void*>(alloc), total);
#endif
        for (size_t k = first; k < last; ++k)
            if (g_regions[k].section) release(g_regions[k].section);
        g_regions.erase(g_regions.begin() + static_cast<std::ptrdiff_t>(first), g_regions.begin() + static_cast<std::ptrdiff_t>(last));
        return TRUE;
    }

    if (type & MEM_DECOMMIT) {
        if (r.section_view) {
            // Windows refuses VirtualFree(MEM_DECOMMIT) on a section view (ERROR_INVALID_PARAMETER); memory.cpp:574
            // documents that and uses VirtualProtect instead, so refusing here keeps the two platforms identical.
            SetLastError(ERROR_INVALID_PARAMETER);
            return FALSE;
        }
        const int lo = region_split_at(a);
        const int hi = region_split_at(a + size);
        for (int k = lo; k >= 0 && k < static_cast<int>(g_regions.size()); ++k) {
            Region& q = g_regions[static_cast<size_t>(k)];
            if (q.base >= a + size) break;
            if (q.state != MEM_COMMIT) continue;
            q.state = MEM_RESERVE;
            q.protect = PAGE_NOACCESS;
        }
        if (lo >= 0) region_coalesce(static_cast<size_t>(lo), hi);
        apply_host_protect(a, size);
        // Decommitted pages leave memory, as on Windows: a later commit reads zeros.
        if (round_up(a) < round_down(a + size))
            ::madvise(reinterpret_cast<void*>(round_up(a)), round_down(a + size) - round_up(a), MADV_DONTNEED);
        return TRUE;
    }

    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
}

BOOL VirtualProtect(LPVOID addr, SIZE_T size, DWORD protect, PDWORD old_protect) {
    const uintptr_t a = reinterpret_cast<uintptr_t>(addr);
    if (a == 0 || size == 0) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    std::lock_guard<std::mutex> guard(g_reg_mu);
    nxos_blocks_show(a, size);
    const int i = region_find(a);
    if (i < 0) {
        SetLastError(ERROR_INVALID_ADDRESS);
        return FALSE;
    }
    if (old_protect) *old_protect = g_regions[static_cast<size_t>(i)].protect;
    const int lo = region_split_at(a);
    const int hi = region_split_at(a + size);
    for (int k = lo; k >= 0 && k < static_cast<int>(g_regions.size()); ++k) {
        Region& r = g_regions[static_cast<size_t>(k)];
        if (r.base >= a + size) break;
        r.protect = protect;
        if (r.state == MEM_RESERVE && (protect & 0xFF) != PAGE_NOACCESS) r.state = MEM_COMMIT;
    }
    if (lo >= 0) region_coalesce(static_cast<size_t>(lo), hi);
    // One pass over the host pages: a guest run that shares a 16 KiB host page with another must not undo it.
    if (!apply_host_protect(a, size)) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    return TRUE;
}

BOOL VirtualProtectEx(HANDLE, LPVOID addr, SIZE_T size, DWORD protect, PDWORD old_protect) {
    return VirtualProtect(addr, size, protect, old_protect);
}

namespace {

// A page range that is not in the table: ask the kernel. Used by crash.cpp:88 (is this address readable?) and by
// diag/testtools walks over the module image, which is in the table, so this is the malloc'd-memory case.
bool host_region_of(uintptr_t a, uintptr_t* base, uintptr_t* size, int* prot) {
#if defined(__APPLE__)
    mach_vm_address_t addr = a;
    mach_vm_size_t len = 0;
    vm_region_basic_info_data_64_t info{};
    mach_port_t object = MACH_PORT_NULL;
    mach_msg_type_number_t count = VM_REGION_BASIC_INFO_COUNT_64;
    if (mach_vm_region(mach_task_self(), &addr, &len, VM_REGION_BASIC_INFO_64,
                       reinterpret_cast<vm_region_info_t>(&info), &count, &object) != KERN_SUCCESS) {
        return false;
    }
    *base = static_cast<uintptr_t>(addr);
    *size = static_cast<uintptr_t>(len);
    *prot = info.protection;
    return true;
#else
    // No portable query: probe one page with mincore, and report a single page so the caller re-queries the next one.
    unsigned char vec = 0;
    if (::mincore(reinterpret_cast<void*>(round_down(a)), host_page(), &vec) != 0) return false;
    *base = round_down(a);
    *size = host_page();
    *prot = PROT_READ | PROT_WRITE;
    return true;
#endif
}

}  // namespace

SIZE_T VirtualQuery(LPCVOID addr, MEMORY_BASIC_INFORMATION* mbi, SIZE_T len) {
    if (!mbi || len < sizeof(MEMORY_BASIC_INFORMATION)) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return 0;
    }
    const uintptr_t a = reinterpret_cast<uintptr_t>(addr);
    std::memset(mbi, 0, sizeof *mbi);

    {
        std::lock_guard<std::mutex> guard(g_reg_mu);
        const int i = region_find(a);
        if (i >= 0) {
            const Region& r = g_regions[static_cast<size_t>(i)];
            mbi->BaseAddress = reinterpret_cast<PVOID>(r.base);
            mbi->AllocationBase = reinterpret_cast<PVOID>(r.base);
            mbi->AllocationProtect = r.protect;
            mbi->RegionSize = r.size;   // the whole region from BaseAddress, as Windows reports it (not the rest from `addr`)
            mbi->State = r.state;
            mbi->Protect = r.protect;
            mbi->Type = r.section_view ? MEM_MAPPED : MEM_PRIVATE;
            return sizeof *mbi;
        }
    }

    uintptr_t base = 0, size = 0;
    int prot = 0;
    if (!host_region_of(a, &base, &size, &prot)) {
        // Nothing there: report free space up to the next region the kernel knows about, which is what a caller
        // walking the address space expects (nvn_gpu_pool.cpp:127 breaks on State != MEM_COMMIT).
        mbi->BaseAddress = reinterpret_cast<PVOID>(a);
        mbi->RegionSize = host_page();
        mbi->State = MEM_FREE;
        mbi->Protect = PAGE_NOACCESS;
        mbi->Type = 0;
        return sizeof *mbi;
    }
    mbi->BaseAddress = reinterpret_cast<PVOID>(base);
    mbi->AllocationBase = reinterpret_cast<PVOID>(base);
    mbi->AllocationProtect = protect_of_posix(prot, false);
    mbi->RegionSize = size;
    mbi->State = MEM_COMMIT;
    mbi->Protect = protect_of_posix(prot, false);
    mbi->Type = MEM_PRIVATE;
    return sizeof *mbi;
}

SIZE_T VirtualQueryEx(HANDLE, LPCVOID addr, MEMORY_BASIC_INFORMATION* mbi, SIZE_T len) {
    return VirtualQuery(addr, mbi, len);
}

BOOL FlushInstructionCache(HANDLE, LPCVOID, SIZE_T) { return TRUE; }   // no instruction cache to flush: D7

// ==================================================================================================================
// the table for os_posix_blocks.cpp
// ==================================================================================================================
namespace nxos {

std::mutex& region_mutex() { return g_reg_mu; }

bool region_plain(uintptr_t a, uintptr_t size) {
    uintptr_t covered = a;
    for (int i = region_find(a); i >= 0 && static_cast<size_t>(i) < g_regions.size() && covered < a + size; ++i) {
        const Region& r = g_regions[static_cast<size_t>(i)];
        if (r.base > covered || !r.own_mapping || r.state != MEM_COMMIT || !(prot_of(r.protect) & PROT_READ)) return false;
        covered = r.base + r.size;
    }
    return covered >= a + size;
}

bool region_writable(uintptr_t a) {
    const int i = region_find(a);
    return i >= 0 && g_regions[static_cast<size_t>(i)].state == MEM_COMMIT && (prot_of(g_regions[static_cast<size_t>(i)].protect) & PROT_WRITE);
}

bool region_apply(uintptr_t a, uintptr_t size) { return apply_host_protect(a, size); }

}  // namespace nxos

// ==================================================================================================================
// sections
// ==================================================================================================================
#if !defined(__ANDROID__)
namespace {
std::atomic<uint32_t> g_section_seq{1};
}
#endif

// [memory] section_dir: a section file grows with the pages the game touches; with less free space than that use plus a reserve the
// device would fill up during play and the game would die on a write fault. Then the section stays anonymous memory (memfd / zram), with
// one log line and a notice. kSectionFileNeed: expected heap use (about 4.5 GiB) plus a 1 GiB reserve.
constexpr uint64_t kSectionFileNeed = (45ull << 30) / 10 + (1ull << 30);
[[maybe_unused]] static bool section_dir_has_room(const std::string& dir) {
    struct statvfs v {};
    if (::statvfs(dir.c_str(), &v) != 0) return true;   // unknown: as before (the open below fails on a missing folder)
    const uint64_t free_b = static_cast<uint64_t>(v.f_bavail) * v.f_frsize;
    if (free_b >= kSectionFileNeed) return true;
    static bool told = false;
    if (!told) {
        told = true;
        const unsigned short_gb = static_cast<unsigned>((kSectionFileNeed - free_b + (1ull << 30) - 1) >> 30);
        NXLOG_W("mem", "section file in %s skipped: %llu MiB free, %llu MiB needed: anonymous shared memory instead", dir.c_str(),
                static_cast<unsigned long long>(free_b >> 20), static_cast<unsigned long long>(kSectionFileNeed >> 20));
        nxrt::notices::post("memory", "Low storage: free about " + std::to_string(short_gb) + " GB for smoother play", 10.0);
    }
    return false;
}

// [memory] section_busy: parts of a section file in MiB ("5436-5512,9708-9749"). The kernel writes every changed page of a file to the
// flash within seconds, again and again for the ones the game writes all the time. Those parts are anonymous shared memory instead.
[[maybe_unused]] static void keep_busy_parts(SectionObj& s) {
#if defined(__ANDROID__)
    const std::string list = nxrt::config_get_str("memory", "section_busy", "");
    uint64_t sum = 0;
    for (const char* p = list.c_str(); *p;) {
        char* e = nullptr;
        const uint64_t a = std::strtoull(p, &e, 10) << 20;
        if (e == p || *e != '-') break;
        const uint64_t b = std::min<uint64_t>(std::strtoull(p = e + 1, &e, 10) << 20, s.size);
        if (e == p) break;
        if (a < b && (s.busy.empty() || a >= s.busy.back().second)) { s.busy.emplace_back(a, b); sum += b - a; }
        p = *e == ',' ? e + 1 : e;
        if (*e && *e != ',') break;
    }
    if (s.busy.empty()) return;
    s.busy_fd = ::memfd_create("nxrt-section-busy", MFD_CLOEXEC);
    if (s.busy_fd < 0 || ::ftruncate(s.busy_fd, static_cast<off_t>(s.size)) != 0) {
        NXLOG_W("mem", "section file: its busy parts stay in the file (errno %d)", errno);
        s.busy.clear();
        return;
    }
    NXLOG_I("mem", "section file: %zu busy parts, %llu MiB, in anonymous shared memory", s.busy.size(), static_cast<unsigned long long>(sum >> 20));
#else
    (void)s;
#endif
}

HANDLE CreateFileMappingW(HANDLE file, void*, DWORD protect, DWORD hi, DWORD lo, LPCWSTR) {
    if (file != INVALID_HANDLE_VALUE) {
        // A named file mapping over a real file is not used by the runtime; refuse rather than silently alias the fd.
        SetLastError(ERROR_CALL_NOT_IMPLEMENTED);
        return nullptr;
    }
    if (!(protect & (SEC_RESERVE | SEC_COMMIT | SEC_IMAGE)) && !(protect & (PAGE_READWRITE | PAGE_READONLY))) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return nullptr;
    }
    const uint64_t size = (static_cast<uint64_t>(hi) << 32) | lo;
    if (size == 0) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return nullptr;
    }
    // [memory] section_dir: a folder on flash. A section is then an unlinked sparse file there instead of anonymous shared memory, so
    // the kernel writes its cold pages back to the file and drops them under memory pressure instead of swapping them (a phone's zram is
    // small and shared with every app). Only touched pages take space; the file is gone with its last fd, also after a crash.
    // Phones only (facts::kPhone): desktop sections are what they were.
    if constexpr (nxrt::facts::kPhone) {
    if (static const std::string dir = nxrt::config_get_str("memory", "section_dir", ""); !dir.empty() && section_dir_has_room(dir)) {
        int fd = -1;
#if defined(O_TMPFILE)
        fd = ::open(dir.c_str(), O_TMPFILE | O_RDWR | O_CLOEXEC, 0600);
#endif
        if (fd < 0) {
            std::string tmpl = dir + "/nxrt-section-XXXXXX";
            fd = ::mkstemp(tmpl.data());
            if (fd >= 0) ::unlink(tmpl.c_str());
        }
        if (fd >= 0 && ::ftruncate(fd, static_cast<off_t>(size)) == 0) {
            NXLOG_I("mem", "section of %llu MiB backed by an unlinked file in %s", static_cast<unsigned long long>(size >> 20), dir.c_str());
            auto* s = new SectionObj();
            s->fd = fd;
            s->size = size;
            keep_busy_parts(*s);
            return s;
        }
        NXLOG_W("mem", "section file in %s failed (errno %d): anonymous shared memory instead", dir.c_str(), errno);
        if (fd >= 0) ::close(fd);
    }
    }
#if defined(__ANDROID__)
    // bionic has no shm_open. A memfd is the same object without a name: sparse after ftruncate (SEC_RESERVE), shared by every
    // MAP_SHARED view, gone with its last fd.
    const int fd = ::memfd_create("nxrt-section", MFD_CLOEXEC);
    if (fd < 0) {
        nxos_set_error_from_errno(errno);
        return nullptr;
    }
    if (::ftruncate(fd, static_cast<off_t>(size)) != 0) {
        const int e = errno;
        ::close(fd);
        nxos_set_error_from_errno(e);
        return nullptr;
    }
    auto* s = new SectionObj();
    s->fd = fd;
    s->size = size;
    return s;
#else
    char name[64];
    for (int attempt = 0; attempt < 8; attempt++) {
        const uint32_t id = g_section_seq.fetch_add(1, std::memory_order_relaxed);
        std::snprintf(name, sizeof name, "/nxrt.%u.%u", static_cast<unsigned>(getpid()), id);
        const int fd = ::shm_open(name, O_RDWR | O_CREAT | O_EXCL, 0600);
        if (fd < 0) {
            if (errno == EEXIST) continue;
            nxos_set_error_from_errno(errno);
            return nullptr;
        }
        // ftruncate on a POSIX shm object is sparse: pages are charged on first touch, which is exactly SEC_RESERVE.
        if (::ftruncate(fd, static_cast<off_t>(size)) != 0) {
            const int e = errno;
            ::close(fd);
            ::shm_unlink(name);
            nxos_set_error_from_errno(e);
            return nullptr;
        }
        // Unlinked at once: the fd keeps the object alive, and a crash (which never runs a destructor) leaves nothing
        // behind. A named object leaked its whole 12 GB per crashed run, tmpfs then filled, and every later mapping
        // faulted with SIGBUS (0xC0000006) on first touch.
        ::shm_unlink(name);
        auto* s = new SectionObj();
        s->fd = fd;
        s->size = size;
        s->name = name;
        return s;
    }
    SetLastError(ERROR_ALREADY_EXISTS);
    return nullptr;
#endif
}

HANDLE CreateFileMappingA(HANDLE file, void* sa, DWORD protect, DWORD hi, DWORD lo, LPCSTR) {
    return CreateFileMappingW(file, sa, protect, hi, lo, nullptr);
}

LPVOID MapViewOfFileEx(HANDLE section, DWORD access, DWORD hi, DWORD lo, SIZE_T size, LPVOID at) {
    auto* s = as<SectionObj>(section, Kind::Section);
    if (!s) {
        SetLastError(ERROR_INVALID_HANDLE);
        return nullptr;
    }
    const uint64_t off = (static_cast<uint64_t>(hi) << 32) | lo;
    uint64_t bytes = size;
    if (bytes == 0) bytes = s->size - off;   // a zero size maps to the end of the section
    if (off >= s->size || off + bytes > s->size) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return nullptr;
    }
    const int prot = (access & FILE_MAP_ALL_ACCESS & (FILE_MAP_READ | FILE_MAP_WRITE)) ? (PROT_READ | PROT_WRITE)
                                                                                      : PROT_READ;
    const uintptr_t want = reinterpret_cast<uintptr_t>(at);
    // Windows fails a fixed view when the range is occupied (ERROR_INVALID_ADDRESS); MAP_FIXED silently unmaps whatever
    // is there, so a candidate that overlaps a driver heap or a thread stack would destroy it and the process would jump
    // to garbage much later (a function pointer read back as 1.0f, pc = 0x3f800000). MAP_FIXED_NOREPLACE gives the
    // Windows answer, and callers (mem/memory.cpp heap_alias) then try their next candidate. macOS has no such flag and
    // keeps the old behaviour.
#if defined(MAP_FIXED_NOREPLACE)
    const int fixed_flag = MAP_FIXED_NOREPLACE;
#else
    const int fixed_flag = MAP_FIXED;
#endif
#if defined(__ANDROID__)
    // Inside the guest range reserved up front (guest_range()) the address is mapped PROT_NONE already, which MAP_FIXED_NOREPLACE
    // refuses: there the shim's own region list says whether the range is taken, and MAP_FIXED replaces the placeholder. The lock
    // is held from that check to the region insert below.
    const bool guest = want && in_guest_range(want, bytes);
    std::unique_lock<std::mutex> guest_lock(g_reg_mu, std::defer_lock);
    if (guest) {
        guest_lock.lock();
        if (region_overlaps(want, bytes)) {
            SetLastError(ERROR_INVALID_ADDRESS);
            return nullptr;
        }
    }
    const int flags = MAP_SHARED | (want ? (guest ? MAP_FIXED : fixed_flag) : 0);
#else
    const int flags = MAP_SHARED | (want ? fixed_flag : 0);
#endif

    // The requested protection is applied per view: the pages are already backed by the section, and a view of pages
    // the owner has not committed yet reads as zeros, which is what MapViewOfFile guarantees on Windows too.
    void* p = ::mmap(want ? reinterpret_cast<void*>(want) : nullptr, bytes, prot, flags, s->fd,
                     static_cast<off_t>(off));
#if defined(MAP_FIXED_NOREPLACE)
    if (p == MAP_FAILED && want && errno == EINVAL) {
        // A kernel before 4.17 answers MAP_FIXED_NOREPLACE with EINVAL instead of EEXIST; that is the only case where the
        // range is worth taking unconditionally (nothing else asked for it).
        p = ::mmap(reinterpret_cast<void*>(want), bytes, prot, MAP_SHARED | MAP_FIXED, s->fd, static_cast<off_t>(off));
    }
#endif
    if (p == MAP_FAILED) {
        if (errno == EEXIST) SetLastError(ERROR_INVALID_ADDRESS);
        else nxos_set_error_from_errno(errno);
        return nullptr;
    }
    if (want && reinterpret_cast<uintptr_t>(p) != want) {
        ::munmap(p, bytes);
        SetLastError(ERROR_INVALID_ADDRESS);
        return nullptr;
    }
    // Every view of the section has its busy parts from the same memfd, or there is no view: two backings would hold two contents.
    for (const auto& [first, second] : s->busy) {
        const uint64_t a = std::max(first, off), b = std::min(second, off + bytes);
        if (a >= b) continue;
        if (::mmap(static_cast<uint8_t*>(p) + (a - off), b - a, prot, MAP_SHARED | MAP_FIXED, s->busy_fd, static_cast<off_t>(a)) != MAP_FAILED) continue;
        nxos_set_error_from_errno(errno);
        ::munmap(p, bytes);
        return nullptr;
    }

#if defined(__ANDROID__)
    if (!guest_lock.owns_lock()) guest_lock.lock();
#else
    std::lock_guard<std::mutex> guard(g_reg_mu);
#endif
    Region r;
    r.base = reinterpret_cast<uintptr_t>(p);
    r.size = bytes;
    r.state = MEM_COMMIT;
    r.protect = protect_of_posix(prot, false);
    r.own_mapping = false;
    r.section_view = true;
    r.section_off = off;
    r.section = s;
    r.alloc_base = r.base;
    retain(s);
    region_insert(r);
    return p;
}

LPVOID MapViewOfFile(HANDLE section, DWORD access, DWORD hi, DWORD lo, SIZE_T size) {
    return MapViewOfFileEx(section, access, hi, lo, size, nullptr);
}

BOOL UnmapViewOfFile(LPCVOID view) {
    const uintptr_t a = reinterpret_cast<uintptr_t>(view);
    if (!a) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    std::lock_guard<std::mutex> guard(g_reg_mu);
    const int i = region_find(a);
    if (i < 0 || g_regions[static_cast<size_t>(i)].base != a) {
        SetLastError(ERROR_INVALID_ADDRESS);
        return FALSE;
    }
    Region& r = g_regions[static_cast<size_t>(i)];
    // a view split by VirtualProtect is several entries: unmap the whole allocation and drop all of them
    const uintptr_t alloc = region_alloc(r);
    size_t first = static_cast<size_t>(i), last = first + 1;
    region_alloc_range(alloc, &first, &last);
    uintptr_t total = 0;
    for (size_t k = first; k < last; ++k) total += g_regions[k].size;
    if (::munmap(reinterpret_cast<void*>(alloc), total) != 0) {
        nxos_set_error_from_errno(errno);
        return FALSE;
    }
    for (size_t k = first; k < last; ++k)
        if (g_regions[k].section) release(g_regions[k].section);
    g_regions.erase(g_regions.begin() + static_cast<std::ptrdiff_t>(first), g_regions.begin() + static_cast<std::ptrdiff_t>(last));
    return TRUE;
}

BOOL FlushViewOfFile(LPCVOID view, SIZE_T size) {
    if (!view) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    // msync on shared memory is a no-op the kernel does not need; report success so the callers do not log a failure.
    (void)size;
    return TRUE;
}

#endif  // !_WIN32
