# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 PKPal contributors
"""Loops that only wait for another thread, and the change that keeps their loads in the compiled code.

To a C++ compiler, a loop that does nothing but read memory until it changes is a loop whose loads give the same value every
time: it may load once and never leave. find() looks for such loops in the instructions of one function, apply() turns their
loads into the poll forms of the read helpers (rdp32() for rd32(), ...), which are done again on every pass.

A loop taken for a wait by mistake only gets slower reads; a missed one can hang the game.

A set of registers is an int with one bit each: x0..x30, SP (31), v0..v31 (32..63), the flags (64). The sets come from the bit
fields in the Arm Architecture Reference Manual (A64), for ARMv8.0, which the console has, and the later load-acquires; what else
came later and is laid out differently ends a way. Capstone only says whether a word is an instruction: its register lists have
errors.
"""
import collections
import functools
import re

MAX_BACK = 512           # how many bytes back the closing jump may go; measured: longest seen in the game: 476
MAX_STORES = 4           # how many steady stores a waiting loop may have; chosen, not measured

Loop = collections.namedtuple('Loop', 'head last pcs kind acquire loads')

# ---------------------------------------------------------------- one instruction
# What it is: a mask of these, 0 for one that ends a way. A load-acquire is LOAD | ACQUIRE, a conditional jump JUMP | COND.
PLAIN, LOAD, ACQUIRE, STORE, WFE, YIELD, JUMP, COND = (1 << i for i in range(8))
END = (0, 0, 0)                                          # (what, registers read, registers written)

_X = tuple(1 << n for n in range(31)) + (0,)             # register 31 is the zero register
_XS = tuple(1 << n for n in range(32))                   # ... or SP
_V = tuple(1 << n for n in range(32, 64))
FLAGS = 1 << 64

# top byte of a direct jump -> the bits of its word that hold the distance
_DISTANCE = [0] * 256
for _top in (0x14, 0x15, 0x16, 0x17):                    # b
    _DISTANCE[_top] = 0x03ffffff
for _top in (0x54, 0x34, 0x35, 0xb4, 0xb5):              # b.cond, cbz, cbnz
    _DISTANCE[_top] = 0x00ffffe0
for _top in (0x36, 0x37, 0xb6, 0xb7):                    # tbz, tbnz
    _DISTANCE[_top] = 0x0007ffe0


def _distance(w):
    """How far the direct jump w goes, in instructions."""
    mask = _DISTANCE[w >> 24]
    field = w & mask
    if field > mask >> 1:
        field -= mask + (mask & -mask)
    return field if mask & 1 else field >> 5


def _branch(w):
    """Jumps, hints, barriers."""
    if _DISTANCE[w >> 24]:
        if w >> 26 == 5:
            return JUMP, 0, 0
        if w >> 24 == 0x54:
            return END if w & 0x10 else (JUMP | COND, FLAGS, 0)
        return JUMP | COND, _X[w & 31], 0
    if w & 0xfffff01f == 0xd503201f:
        hint = w >> 5 & 127
        if hint in (3, 4, 5):                            # wfi, sev, sevl
            return END
        return {1: YIELD, 2: WFE}.get(hint, PLAIN), 0, 0
    if w & 0xfffff0ff in (0xd50330bf, 0xd503309f, 0xd50330df):   # dmb, dsb, isb
        return PLAIN, 0, 0
    return END


def _immediate(w):
    """Data processing with an immediate."""
    rd, rn, group, opc = w & 31, w >> 5 & 31, w >> 23 & 7, w >> 29 & 3
    if group < 2:                                        # adr, adrp
        return PLAIN, 0, _X[rd]
    if group == 2:                                       # add, sub
        return (PLAIN, _XS[rn], _X[rd] | FLAGS) if opc & 1 else (PLAIN, _XS[rn], _XS[rd])
    if group == 4:                                       # and, orr, eor, ands
        return (PLAIN, _X[rn], _X[rd] | FLAGS) if opc == 3 else (PLAIN, _X[rn], _XS[rd])
    if group == 5:                                       # movn, movz, movk
        return PLAIN, _X[rd] if opc == 3 else 0, _X[rd]
    if group == 6:                                       # sbfm, bfm, ubfm
        return PLAIN, _X[rn] | (_X[rd] if opc == 1 else 0), _X[rd]
    if group == 7:                                       # extr
        return PLAIN, _X[rn] | _X[w >> 16 & 31], _X[rd]
    return END


def _register(w):
    """Data processing between general registers."""
    rd, rn, rm, opc = w & 31, w >> 5 & 31, w >> 16 & 31, w >> 29 & 3
    pair = _X[rn] | _X[rm]
    if not w >> 28 & 1:
        if not w >> 24 & 1:                              # logical: opc 3 is ands, bics
            return PLAIN, pair, _X[rd] | (FLAGS if opc == 3 else 0)
        if not w >> 21 & 1:                              # add, sub with a shifted register
            return PLAIN, pair, _X[rd] | (FLAGS if opc & 1 else 0)
        reads = _XS[rn] | _X[rm]                         # ... with an extended one
        return (PLAIN, reads, _X[rd] | FLAGS) if opc & 1 else (PLAIN, reads, _XS[rd])
    if w >> 24 & 1:                                      # madd, smaddl, ...; bit 22: smulh, umulh, which add nothing
        return PLAIN, pair | (0 if w >> 22 & 1 else _X[w >> 10 & 31]), _X[rd]
    group = w >> 21 & 7
    if group == 0 and not w >> 10 & 63:                  # adc, sbc
        return PLAIN, pair | FLAGS, _X[rd] | (FLAGS if opc & 1 else 0)
    if group == 2:                                       # ccmn, ccmp; bit 11: rm is a constant
        return PLAIN, FLAGS | (_X[rn] if w >> 11 & 1 else pair), FLAGS
    if group == 4:                                       # csel, ...
        return PLAIN, pair | FLAGS, _X[rd]
    if group == 6 and not opc & 1:
        if opc & 2:                                      # rbit, clz, ...; rm is part of the operation
            return END if rm else (PLAIN, _X[rn], _X[rd])
        if w >> 10 & 63 in (2, 3, 8, 9, 10, 11, 16, 17, 18, 19, 20, 21, 22, 23):   # division, shifts, crc32
            return PLAIN, pair, _X[rd]
    return END


def _scalar_float(w):
    """Floating point on single values, and conversions from and to general registers."""
    rd, rn, rm = w & 31, w >> 5 & 31, w >> 16 & 31
    pair = _V[rn] | _V[rm]
    if w >> 24 & 1:                                      # fmadd, ...
        return PLAIN, pair | _V[w >> 10 & 31], _V[rd]
    form = w >> 10 & 3
    if not w >> 21 & 1 or not w >> 10 & 63:              # conversions, fmov
        opcode = rm & 7
        if opcode in (2, 3, 7):                          # from a general register; rmode 1 is fmov v.d[1], x
            return PLAIN, _X[rn] | (_V[rd] if rm == 15 else 0), _V[rd]
        return PLAIN, _V[rn], _X[rd]
    if form == 1:                                        # fccmp
        return PLAIN, pair | FLAGS, FLAGS
    if form == 2:                                        # fmul, fadd, ...
        return PLAIN, pair, _V[rd]
    if form == 3:                                        # fcsel
        return PLAIN, pair | FLAGS, _V[rd]
    if w >> 12 & 1:                                      # fmov with a constant
        return PLAIN, 0, _V[rd]
    if w >> 13 & 1:                                      # fcmp; bit 3: with zero
        return PLAIN, _V[rn] if w >> 3 & 1 else pair, FLAGS
    return PLAIN, _V[rn], _V[rd]                         # fabs, fcvt, ...


def _vector(w):
    """Advanced SIMD. `keeps`: the instruction leaves or uses part of its target, so it reads it as well."""
    if w >> 31:                                          # sha3, sm4, ...
        return END
    rd, rn, rm = w & 31, w >> 5 & 31, w >> 16 & 31
    scalar, u = w >> 28 & 1, w >> 29 & 1
    upper = w >> 30 & 1 and not scalar                   # the "2" form, where the operation has one
    reads, keeps = _V[rn], False
    if w >> 24 & 1:
        if not w >> 10 & 1:                              # by element
            opcode = w >> 12 & 15
            if opcode not in ((0, 2, 4, 6, 9, 10) if u else (1, 2, 3, 5, 6, 7, 8, 9, 10, 11, 12, 13)):
                return END
            reads |= _V[rm if w >> 23 & 1 else rm & 15]  # 16-bit elements: bit 20 belongs to the index
            keeps = opcode < 8
        elif w >> 19 & 15:                               # shift by a constant
            opcode = w >> 11 & 31
            keeps = opcode in (2, 6) or u and opcode in (8, 10) or upper and 16 <= opcode <= 19
        else:                                            # movi, fmov; orr, bic with a constant
            cmode = w >> 12 & 15
            reads, keeps = 0, cmode & 1 and cmode < 12
    elif w >> 21 & 1:
        if w >> 10 & 1:                                  # three registers: saba, mla, fmla, fmlal, bsl, bit, bif keep
            opcode = w >> 11 & 31
            reads |= _V[rm]
            keeps = opcode in (15, 18, 25) or (opcode == 3 and w >> 22 & 3 if u else opcode == 29)
        elif not w >> 11 & 1:                            # three registers, long and narrow
            opcode = w >> 12 & 15
            reads |= _V[rm]
            keeps = opcode in (5, 8, 9, 10, 11) or upper and opcode in (4, 6)
        else:
            group, opcode = w >> 17 & 15, w >> 12 & 31
            if group == 0:                               # two registers: suqadd, sadalp, xtn2, sqxtn2, fcvtn2 keep
                keeps = opcode in (3, 6) or upper and opcode in (18, 20, 22)
            elif group == 4:                             # sha1su1, sha256su0; aese, aesd
                keeps = opcode in ((1, 2) if scalar else (4, 5))
            elif group != 8:                             # 8: across the lanes
                return END
    elif w >> 15 & 1:
        return END
    elif w >> 10 & 1:                                    # copies of one element
        if w >> 22 & 3:
            return END
        if u:                                            # ins from an element
            keeps = True
        else:
            opcode = w >> 11 & 15
            if opcode in (5, 7):                         # smov, umov
                return PLAIN, reads, _X[rd]
            if opcode in (1, 3):                         # dup, ins from a general register
                reads, keeps = _X[rn], opcode == 3
            elif opcode:
                return END
    else:
        reads |= _V[rm]
        if scalar:                                       # sha1c, sha256h, ...
            keeps = True
        elif not u and not w >> 11 & 1:                  # tbl, tbx: a table of one to four registers
            for i in range(1, (w >> 13 & 3) + 1):
                reads |= _V[(rn + i) & 31]
            keeps = w >> 12 & 1
    return PLAIN, reads | (_V[rd] if keeps else 0), _V[rd]


def _structure(w):
    """LD1..LD4, ST1..ST4 and the one-lane and all-lanes forms."""
    rt, rn, rm = w & 31, w >> 5 & 31, w >> 16 & 31
    lane = False
    if w >> 24 & 1:
        count = (w >> 13 & 1) * 2 + (w >> 21 & 1) + 1
        lane = w >> 14 & 3 != 3                          # 3: ld1r, ..., which fill every lane
    else:
        count = {0: 4, 2: 4, 4: 3, 6: 3, 7: 1, 8: 2, 10: 2}.get(w >> 12 & 15)
        if not count:
            return END
    regs = 0
    for i in range(count):
        regs |= _V[(rt + i) & 31]
    reads, moved = _XS[rn], 0
    if w >> 23 & 1:                                      # moves the address register, by rm or by the size
        reads, moved = reads | _X[rm], _XS[rn]
    if w >> 22 & 1:
        return LOAD, reads | (regs if lane else 0), regs | moved
    return STORE, reads | regs, moved


def _memory(w):
    """Loads, stores, prefetches. Exclusive stores and atomic operations end a way."""
    group, size, vector = w >> 27 & 7, w >> 30, w >> 26 & 1
    if group == 1 and vector:
        return _structure(w)
    base, bank = _XS[w >> 5 & 31], _V if vector else _X
    what, regs, index, moved = LOAD, bank[w & 31], 0, 0
    if group == 1:                                       # exclusive and ordered
        ordered = w >> 23 & 1
        load = w >> 22 & 1
        if w >> 24 & 1 or not ordered and not load:
            return END
        if w >> 21 & 1:
            if ordered or size < 2:                      # cas, casp
                return END
            regs |= _X[w >> 10 & 31]
        if ordered:
            what |= ACQUIRE
    elif group == 3 and not w >> 24 & 1:                 # from a fixed address
        return (PLAIN, 0, 0) if size == 3 and not vector else (LOAD, 0, regs)
    elif group == 3:                                     # ldapur, stlur
        if vector or w >> 21 & 1 or w >> 10 & 3:
            return END
        load = w >> 22 & 3
        what |= ACQUIRE
    elif group == 5:                                     # pairs
        load = w >> 22 & 1
        if size == 1 and not vector and not load:        # stgp
            return END
        regs |= bank[w >> 10 & 31]
        if w >> 23 & 1:
            moved = base
    else:
        load = w >> 22 & (1 if vector else 3)
        if not w >> 24 & 1:
            mode = w >> 10 & 3
            if not w >> 21 & 1:
                if mode & 1:                             # 1 after, 3 before the access
                    moved = base
            elif w & 0x3ffffc00 == 0x38bfc000:           # ldapr
                what |= ACQUIRE
            elif mode == 2:
                index = _X[w >> 16 & 31]
            else:
                return END
        if size == 3 and load == 2 and not what & ACQUIRE:
            return PLAIN, 0, 0                           # prfm
    if load:
        return what, base | index, regs | moved
    return STORE, base | index | regs, moved


@functools.cache
def _capstone():
    import capstone                                      # only when a function has a loop to look at
    return capstone.Cs(capstone.CS_ARCH_ARM64, capstone.CS_MODE_ARM)


@functools.lru_cache(maxsize=1 << 16)
def _decode(w):
    group = w >> 25 & 15
    if group in (10, 11):
        return _branch(w)
    if group in (8, 9):
        effect = _immediate(w)
    elif group in (5, 13):
        effect = _register(w)
    elif group in (7, 15):
        effect = _scalar_float(w) if w >> 28 & 1 and not w >> 30 & 1 else _vector(w)
    elif group >= 4:
        effect = _memory(w)
    else:                                                # not allocated, SVE, SME
        return END
    if effect[0] and next(_capstone().disasm_lite(w.to_bytes(4, 'little'), 0), None):
        return effect
    return END


# ---------------------------------------------------------------- one loop
def _ways(insns, after, jumps, closed):
    """The instructions on the ways from the head (0) to one of `jumps` that stay in the stretch and off `closed`, sorted."""
    seen, todo, before = {0}, [0], collections.defaultdict(list)
    if not insns[0][0] or 0 in closed:
        return []
    while todo:
        i = todo.pop()
        for n in after[i]:
            if insns[n][0] and n not in closed:
                before[n].append(i)
                if n not in seen:
                    seen.add(n)
                    todo.append(n)
    ways = {j for j in jumps if j in seen}
    todo = list(ways)
    while todo:
        for p in before[todo.pop()]:
            if p not in ways:
                ways.add(p)
                todo.append(p)
    return sorted(ways)


def _carries(insns, after, ways, written):
    """Whether a pass reads a register that an earlier pass wrote: one that is written in the loop, and read where not every
    way from the head has written it yet."""
    known = dict.fromkeys(ways, -1)                      # what every way to the instruction has written
    known[0] = 0
    changed = True
    while changed:
        changed = False
        for i in ways:
            out = known[i] | insns[i][2]
            for n in after[i]:
                if n in known and known[n] & ~out:
                    known[n] &= out
                    changed = True
    return any(insns[i][1] & written & ~known[i] for i in ways)


def _waiting(insns, words, jumps):
    """The instructions of the waiting loop that `jumps` close, as (sorted indexes, what they are together), or None."""
    size = max(jumps) + 1
    after = []                                           # where each instruction goes on; back to the head is the pass's end
    for i in range(size):
        what = insns[i][0]
        to = [i + _distance(words[i])] if what & JUMP else []
        if what & COND or not what & JUMP:
            to.append(i + 1)
        after.append([n for n in to if 0 < n < size])
    closed = set()
    while True:
        ways = _ways(insns, after, jumps, closed)
        if not ways:
            return None
        together = written = 0
        for i in ways:
            together |= insns[i][0]
            written |= insns[i][2]
        stores = [i for i in ways if insns[i][0] & STORE]
        varying = [i for i in stores if insns[i][1] & written]       # one that moves its address register reads it too
        if not varying and len(stores) <= MAX_STORES:
            break
        closed.update(varying or stores)
    if not together & (LOAD | WFE | YIELD | COND) or _carries(insns, after, ways, written):
        return None
    return ways, together


def _kind(together):
    if together & WFE:
        return 'wfe'
    if together & YIELD:
        return 'yield'
    if not together & LOAD:
        return 'register'
    return 'poll_store' if together & STORE else 'poll'


def find(word, entry, end):
    """The waiting loops of the function [entry, end), by address. word(address) -> instruction."""
    words = [word(a) for a in range(entry, end, 4)]
    closing = {}                                         # head -> the jumps back to it
    for i, w in enumerate(words):
        mask = _DISTANCE[w >> 24]
        if mask and not 0 < w & mask <= mask >> 1:       # not a forward jump
            head = i + _distance(w)
            if head >= 0 and (i - head) * 4 <= MAX_BACK:
                closing.setdefault(head, []).append(i - head)
    loops = []
    for head, jumps in sorted(closing.items()):
        part = words[head:head + jumps[-1] + 1]
        insns = [_decode(w) for w in part]
        found = _waiting(insns, part, jumps)
        if not found and len(jumps) > 1:
            alone = [(j, r) for j in jumps if (r := _waiting(insns, part, [j]))]
            if alone:
                jumps = [j for j, _ in alone]
                found = _waiting(insns, part, jumps)
                if not found:
                    jumps, found = [alone[0][0]], alone[0][1]
        if not found:
            continue
        ways, together = found
        at = entry + head * 4
        loops.append(Loop(at, at + jumps[-1] * 4, [at + i * 4 for i in ways], _kind(together), bool(together & ACQUIRE),
                          [at + i * 4 for i in ways if insns[i][0] & (LOAD | ACQUIRE) == LOAD]))
    return loops


# ---------------------------------------------------------------- the statements
_POLL = {'rd8(': 'rdp8(', 'rd16(': 'rdp16(', 'rd32(': 'rdp32(', 'rd64(': 'rdp64(', 'rdv(': 'rdvp(', 'nx::ld<': 'nx::ld_poll<'}
_READ = re.compile(r'\b(?:%s)' % '|'.join(map(re.escape, _POLL)))
_ATOMIC = re.compile(r'\b(?:__atomic_load_n\b|nx::ld_acq<|nx::ldar<|ldxp128\()')


class Stats:
    """What apply() found and changed. add() sums them over functions and worker processes."""

    def __init__(self):
        self.loops = self.funcs = self.loads = self.yields = self.acquire = 0
        self.kinds = collections.Counter()
        self.unprotected = []                            # loads whose statement has no read helper and is no atomic read

    def add(self, other):
        self.loops += other.loops
        self.funcs += other.funcs
        self.loads += other.loads
        self.yields += other.yields
        self.acquire += other.acquire
        self.kinds.update(other.kinds)
        self.unprotected += other.unprotected

    def line(self, module):
        kinds = ', '.join('%s %d' % k for k in sorted(self.kinds.items()))
        return ('%s: spin loops %d in %d functions%s   with load-acquire %d   poll loads %d   yield hints %d   loads left plain %d'
                % (module, self.loops, self.funcs, ' (%s)' % kinds if kinds else '', self.acquire, self.loads, self.yields,
                   len(self.unprotected)))


def poll_text(statement):
    """The statement with its read helpers in their poll form -> (statement, changed?)."""
    text, count = _READ.subn(lambda m: _POLL[m[0]], statement)
    return text, count > 0


def apply(lines, loops, stats, yield_hint):
    """The function's [(address, statement)] with the loads of `loops` as poll loads; yield_hint: nx_spin_hint(2) at their heads."""
    if not loops:
        return lines
    stats.funcs += 1
    stats.loops += len(loops)
    stats.acquire += sum(loop.acquire for loop in loops)
    stats.kinds.update(loop.kind for loop in loops)
    loads = {a for loop in loops for a in loop.loads}
    # not in front of the last statement: the lifter tells from its first words whether the function can run off its end
    hints = {loop.head for loop in loops if loop.kind not in ('wfe', 'yield')} - {lines[-1][0]} if yield_hint else ()
    out = []
    for pc, text in lines:
        if pc in loads:
            text, changed = poll_text(text)
            if changed:
                stats.loads += 1
            elif not _ATOMIC.search(text):
                stats.unprotected.append(pc)
        if pc in hints:
            text = 'nx_spin_hint(2); ' + text
            stats.yields += 1
        out.append((pc, text))
    return out
