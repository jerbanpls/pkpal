// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
// Taking memory away from 64 KiB blocks of the private guest heap without the guest noticing (src/mem/giveback.cpp decides which and
// when; Linux and Android). Every change runs under the lock of the shim's region table, so no VirtualAlloc / VirtualFree /
// VirtualProtect of the process runs beside it, and what the table says about a block (committed, its protection) never changes here.
//
// Blocks of zeros (nxos_zero_block): read-only, looked at once more, dropped. They read zeros and stay accessible.
// Idle blocks: hidden first (no access, contents in place); one that nobody touched for a while is packed into a store and its memory
// dropped. Whoever needs a hidden or packed block gets it back whole, in one step: a CPU access faults and asks nxos_blocks_settle, the
// VirtualX calls show their range themselves, and a range the operating system is about to use is shown by nxos_blocks_fence. The
// contents are put in through /proc/self/mem while the block is still without access, so no thread sees it half filled. Where the system
// refuses that file (Android), the block's pages are filled at another address and moved in, without access as well.
//
// One thread (the walker) calls zero_block, hide, pack and open / close; the rest is for any thread.
#pragma once
#include <cstdint>

using NxosInUse = bool (*)(uint64_t lo, uint64_t hi);   // asked under the lock: atomics only

constexpr uint64_t kNxosBlock = 0x10000;

enum class NxosBlock {
    NotZero,        // zero_block
    Zero,           // zero_block: only looked at
    Done,
    Busy,           // in_use said so, or not plain private memory that is committed and readable, or (pack) touched meanwhile
    Incompressible, // pack: shown again
    Full,           // pack: no room in the store, shown again; hide: too many mappings of their own
    Failed,         // the system refused: nothing changed for the guest
};

// Looks whether the block is zero; with `give` its memory then goes back to the system.
NxosBlock nxos_zero_block(uint64_t block, bool give, NxosInUse in_use);

// Before the first hide: blocks of [base, base + size), a store of at most `store` bytes. Null, or why it cannot work here.
const char* nxos_blocks_open(uint64_t base, uint64_t size, uint64_t store);
const char* nxos_blocks_way();   // how contents are put in, for the log; after open
void nxos_blocks_close();   // shows every block; no hide afterwards
NxosBlock nxos_block_hide(uint64_t block, NxosInUse in_use);
NxosBlock nxos_block_pack(uint64_t block);   // a hidden block

enum class NxosBlockState { Shown, Hidden, Packed };
NxosBlockState nxos_block_state(uint64_t block);

struct NxosBlockStats {
    uint64_t packed = 0;         // blocks packed now
    uint64_t store_bytes = 0;    // of the store in use
    uint64_t shown_hidden = 0, shown_packed = 0;   // blocks brought back so far
    uint64_t unpack_ns = 0, unpack_ns_max = 0;     // for the packed ones
};
NxosBlockStats nxos_block_stats();
void nxos_block_stats_reset_max();

// A fault at p, a read or a write (kFaultAccess...): true when the access can run again. A hidden or packed block is back; or the table
// allows the access at p, which means that the fault met a step in progress (waited for here) or a block that is back already.
bool nxos_blocks_settle(uint64_t p, uint64_t access);
// Waits for a step in progress and shows the blocks of the range. After a range was published for in_use, none of it is taken again.
void nxos_blocks_fence(uint64_t p, uint64_t size);

// For os_posix_mem.cpp, the table's lock held: shows the blocks of the range before their protection changes.
void nxos_blocks_show(uint64_t p, uint64_t size);
