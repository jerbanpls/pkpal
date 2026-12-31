// SPDX-License-Identifier: GPL-3.0-or-later
// Guest address space on the host. Guest pointers are host pointers (identity map): the loader reserves each module's
// image at the address it was lifted for; the heap is a view of a pagefile-backed section so that further views (NVN
// memory pools, shared memory, MapMemory aliases) can alias the same physical pages.
#pragma once
#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

namespace nxrt::mem {

// ---- address-space layout: fixed offsets from one guest base ----------------------------------------------------------------
// The canonical layout: every document, site list, config value and comment in this repository writes guest addresses as if the
// layout started here (main at 0x7100000000), and every value is above what a Windows process with HIGHENTROPYVA off uses. A target
// whose user address space cannot hold 0x7000000000..0x8000000000 builds with another base (runtime/cmake/guest_layout.cmake, the
// only place one is chosen, reaches this file as NXRT_GUEST_BASE); the regions keep their offsets. Android does (0x1000000000).
constexpr uint64_t kCanonicalBase = 0x7000000000ull;
#ifdef NXRT_GUEST_BASE
constexpr uint64_t kGuestBase = NXRT_GUEST_BASE;
#else
constexpr uint64_t kGuestBase = kCanonicalBase;
#endif
// What moves a canonical address written in code to this build's layout (`0x7500000000ull + kGuestSlide`): 0 at the canonical
// base, so such an expression folds to the literal itself. Modular (unsigned) arithmetic, so a base below canonical works too.
constexpr uint64_t kGuestSlide = kGuestBase - kCanonicalBase;
constexpr uint64_t kLayoutSize = 0x1000000000ull;               // 64 GiB: every region below lies in [kGuestBase, kLayoutEnd)
constexpr uint64_t kLayoutEnd = kGuestBase + kLayoutSize;
constexpr uint64_t kMainBase = kGuestBase + 0x100000000ull;     // main module image (the game): its lifted address, identity mapped
constexpr uint64_t kRemoteBase = kGuestBase + 0x200000000ull;   // Switch 2 remote region (svcGetInfo 29/30): reserved address space
constexpr uint64_t kRemoteSize = 0x100000000ull;   // 4 GiB
constexpr uint64_t kHleBase = kGuestBase + 0xF00000000ull;      // placeholder addresses for host functions (never mapped): see dispatch.h
constexpr uint64_t kHleSize = 0x1000000ull;         // 16 bytes per thunk
constexpr uint64_t kSdkBase = kGuestBase + 0x500000000ull;      // sdk / subsdk modules sit at their own bases from here on
constexpr uint64_t kHeapBase = kGuestBase + 0x800000000ull;     // primary view of the heap section (svcSetHeapSize / nn::os memory heap)
constexpr uint64_t kHeapMax = 0x300000000ull;       // 12 GiB for the heap view (Switch 2 applications use 8+ GiB)
constexpr uint64_t kAliasBase = kGuestBase + 0x300000000ull;    // views of heap pages made on request (pools, shared memory, MapMemory)
constexpr uint64_t kAliasSize = 0x200000000ull;     // 8 GiB, between the remote region and the sdk slot
constexpr uint64_t kStackBase = kGuestBase + 0xC00000000ull;    // guest thread stacks handed out by the runtime
constexpr uint64_t kStackSize = 0x100000000ull;
constexpr uint64_t kKernelBase = kGuestBase + 0xE00000000ull;   // TLS regions, main-thread stack, kernel-owned memory
constexpr uint64_t kKernelSize = 0x100000000ull;
constexpr uint64_t kPage = 0x1000;
constexpr uint64_t kAllocGranularity = 0x10000;     // views of a section start at multiples of 64 KiB

// The ASLR region GetInfo reports (svcGetInfo 0/1): where the SDK places its random mappings, the per-thread stack guards
// above all. It must be memory the host can actually hand out at an exact address, which rules out the low 512 GiB on
// macOS: the kernel reserves 0xfc0000000-0x7000000000 as a 385 GiB PROT_NONE guard in every process, and the executable
// itself sits at 4-4.5 GiB. The slot below the main module is inside the guest segment and free of both.
constexpr uint64_t kAslrBase = kGuestBase;
constexpr uint64_t kAslrSize = 0x100000000ull;      // 4 GiB, kAslrBase..kMainBase

static_assert(kGuestBase % 0x100000000ull == 0, "the layout starts on a 4 GiB boundary");
static_assert(kLayoutEnd <= (1ull << 39), "the guest address space is 39 bits (svcGetInfo AddressSpaceSize)");
static_assert(kKernelBase + kKernelSize <= kHleBase && kHleBase + kHleSize <= kLayoutEnd, "every region lies inside the layout");

enum class Prot { None, R, RW, RX, RWX };

struct Config {
    uint64_t heap_reserve = 0;        // bytes of section; 0 = [memory] heap_gb from the config (default 6 GiB)
    bool reserve_regions = true;      // reserve the stack and kernel regions (heap view is made by heap_create)
};

bool init(const Config& cfg = {});    // idempotent; reserves stack + kernel regions, creates nothing else
void shutdown();                      // unmaps everything this module created (tests)
bool initialised();

// ---- plain fixed mappings (images, stacks) --------------------------------------------------------------------------
// Reserve address space at exactly `addr`. Returns false when the range is not free.
bool reserve_fixed(uint64_t addr, uint64_t size, const char* tag);
bool release_fixed(uint64_t addr);                           // release a reservation made by reserve_fixed (whole region)
bool commit(uint64_t addr, uint64_t size, Prot p = Prot::RW);   // MEM_COMMIT (inside a reserve_fixed range or a heap view)
bool decommit(uint64_t addr, uint64_t size);
bool protect(uint64_t addr, uint64_t size, Prot p);
uint64_t alloc_kernel(uint64_t size, uint64_t align = kPage);   // committed RW memory from the kernel region (bump allocator)
bool is_mapped(uint64_t addr, uint64_t size);                // every byte of the range is committed and accessible (VirtualQuery)

// ---- heap section ---------------------------------------------------------------------------------------------------
// One pagefile-backed section (SEC_RESERVE, nothing is charged until committed) with a primary view at kHeapBase. On Linux
// ([memory] heap_section = auto; natively and under Wine) it is plain private memory instead: sections are backed by shared files there
// (Wine's, and the POSIX shim's memfd), and Linux GPU drivers import only anonymous memory (VK_EXT_external_memory_host through amdgpu
// userptr is anonymous-only), so no pool could reach the GPU. Without a section there are no alias or private views (heap_alias /
// heap_private_view return 0 / nullptr).
bool heap_create(uint64_t reserve_bytes);       // 0 = use the configured size; a second call is ignored
bool heap_exists();
bool heap_has_section();                        // false: private memory, no other views of the heap pages
bool heap_section_planned();                    // the same, or before the heap exists what heap_create makes
// [memory] zero_reclaim: large zero fills and decommitted pages are given back to the host (libc_hle.cpp, heap_decommit, the POSIX
// shim's VirtualFree). Default: on on a phone whose heap is a section (heap_has_section: a shared file or memfd mapping), off
// elsewhere; an ini or environment value wins. No lock: safe from any thread, also while the heap lock is held.
bool zero_reclaim_on();
uint64_t heap_reserved();                       // section size
// Heap offsets [first, second) the game writes all the time, in order; told by the game layer before the heap exists. A section in a file
// ([memory] section_dir) keeps them in memory: the kernel writes every changed page of a file to the flash within seconds, so there the
// same few hundred MiB went out again and again (an 8 GB phone: 75 to 135 MB/s in play, now under 1). No effect on any other heap.
void heap_busy_parts(std::vector<std::pair<uint64_t, uint64_t>> parts);
std::vector<std::pair<uint64_t, uint64_t>> heap_busy_parts();
uint64_t heap_planned();                        // section size, or before the heap exists the size heap_create(0) makes
// True when every page of [addr, +size) is in the heap, committed and read-write as far as the guest is concerned (pages the write tracker
// made read-only count as read-write). False also means "not known here": ask the host. Takes the heap lock, so never with a region lock of
// the write tracker held; heap_protects() counts the changes that can turn a yes into a no, and is free of locks.
bool heap_is_rw(uint64_t addr, uint64_t size);
uint64_t heap_protects();
bool heap_commit(uint64_t offset, uint64_t size);     // commit [kHeapBase+offset, +size) (page granularity)
uint32_t heap_commit_error();                   // GetLastError of the last heap_commit that failed (0: none failed)
bool heap_decommit(uint64_t offset, uint64_t size);
uint64_t heap_committed();                      // bytes committed through heap_commit minus heap_decommit
// Another view of section pages [offset, offset+size). offset and size must be multiples of kAllocGranularity.
// `at` == 0 picks a free range in the alias region. Returns the guest(=host) address or 0. The pages must be committed
// (in the section) before they are touched through any view.
uint64_t heap_alias(uint64_t offset, uint64_t size, uint64_t at = 0, Prot p = Prot::RW);
bool heap_alias_unmap(uint64_t view_addr);      // unmap a view returned by heap_alias
// A view of section pages [offset, offset+size) at an address the system picks, outside the guest-visible alias region (the guest never sees it).
// offset must be a multiple of kAllocGranularity. The GPU import of a pool goes through such a view: the driver walks the whole mapping that
// contains the imported range, so importing 64 KB of the multi-gigabyte primary view cost tens of milliseconds, a small view costs 0.05 ms (S18).
void* heap_private_view(uint64_t offset, uint64_t size);
bool heap_private_view_unmap(void* view);
// [memory] lazy_commit: heap pages the guest committed are charged to the host on first touch. A caller that hands primary-view pages to
// something that cannot take a fault (a driver import) commits them first with this. It keeps the pages themselves, so
// giving memory back stops for good (src/mem/giveback.h). No-op without either.
void heap_materialize(uint64_t addr, uint64_t size);
// (section offset, size) of every alias view made by heap_alias (the write tracker bans those pages, nxrt/write_watch.h).
void heap_alias_ranges(std::vector<std::pair<uint64_t, uint64_t>>& out);

// ---- Horizon-style memory map for svcQueryMemory --------------------------------------------------------------------
// What the console would say lies at an address. Kept beside the real mappings (src/mem/memory_map.cpp); starts empty: all free.
namespace MapState {   // the console's MemoryType numbers
constexpr uint32_t Free = 0x00, Io = 0x01, Static = 0x02, Code = 0x03, CodeData = 0x04, Heap = 0x05, Shared = 0x06, AliasCodeData = 0x09,
                   Stack = 0x0B, ThreadLocal = 0x0C, Transfer = 0x0D, Alias = 0x0E, Inaccessible = 0x10;
}
struct MapBlock {
    uint64_t addr = 0, size = 0;
    uint32_t state = MapState::Free;
    uint32_t perm = 0;                          // bit 0 read, 1 write, 2 execute
};
// [addr, addr+size) becomes one block of this state; blocks that stick out keep their outside parts. Free removes. Equal neighbours stay
// apart: the game sees the blocks as they were recorded. Size 0 or a range past the last 64-bit address: nothing happens. Any thread.
void map_record(uint64_t addr, uint64_t size, uint32_t state, uint32_t perm);
// The block that holds addr, or the whole free gap around it (up to the end of the 39-bit address space behind the last block). Any thread.
MapBlock map_at(uint64_t addr);

}  // namespace nxrt::mem
