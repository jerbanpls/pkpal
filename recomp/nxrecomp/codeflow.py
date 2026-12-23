# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 PKPal contributors
"""What instruction words do to registers and where control goes in one function, on raw words (for jumptables.py).

`Flow` holds the ways between the instructions of a function and follows a register's value backwards over them: where it was set, which
constants it may be, how many values a range check leaves it."""
import array
import bisect
import functools
import re

from .lift import sext

ENTRY, UNKNOWN = -1, -2          # sources of a value besides instruction numbers: set before the function, not known
NOP = 0xd503201f
MAX_COUNT = 1 << 16              # a range check above this is none of a jump table
MAX_COPIES = 12                  # definitions followed one after the other for one value
MAX_STEPS = 60000                # instructions and ways looked at in one search
MAX_WORK = 4000000               # ... and in all searches of one function; its jumps stay unresolved beyond that

M64 = (1 << 64) - 1
CALL = (1 << 19) - 1 | 1 << 30   # x0 to x18 and x30: what a call may change
LS, LO = 9, 3                    # conditions: unsigned lower or same, unsigned lower

BRANCHES = re.compile(rb'[\x14-\x17\x34-\x37\x54\xb4-\xb7\xd4\xd6\xd7]')         # top bytes: every branch but bl, and exceptions


# ---------------------------------------------------------------------------------------------------- one instruction word
def memory_access(w):
    """(registers loaded, registers stored, base register with write-back or None) of a load or store; masks of x0 to x30."""
    rt, rn, rt2, rs = w & 31, w >> 5 & 31, w >> 10 & 31, w >> 16 & 31
    simd = w >> 26 & 1
    got = put = 0
    back = None
    if w & 0x3b000000 == 0x18000000:                             # literal
        if not simd and w >> 30 != 3:
            got = 1 << rt
    elif w & 0x3f000000 == 0x08000000:                           # exclusive, ordered, compare and swap
        load, ordered, pair = w >> 22 & 1, w >> 23 & 1, w >> 21 & 1
        if pair and (ordered or w >> 31 == 0):                   # cas; casp
            got, put = 1 << rs, 1 << rs | 1 << rt
            if not ordered:
                got, put = got | got << 1, put | put << 1
        elif load:
            got = 1 << rt | (1 << rt2 if pair else 0)
        else:
            put = 1 << rt | (1 << rt2 if pair else 0)
            got = 0 if ordered else 1 << rs                      # the status of a store exclusive
    elif w & 0x3a000000 == 0x28000000:                           # pair
        regs = 0 if simd else 1 << rt | 1 << rt2
        got, put = (regs, 0) if w >> 22 & 1 else (0, regs)
        if w >> 23 & 1:
            back = rn
    elif w & 0x3a000000 == 0x38000000:                           # one register
        loads = w >> 22 & 3
        if w & 0x01200c00 == 0x00200000:                         # atomic memory operation
            got, put = 1 << rt, 1 << rs
        elif not simd and w >> 30 == 3 and loads == 2:           # prefetch
            return 0, 0, None
        elif not simd:
            got, put = (1 << rt, 0) if loads else (0, 1 << rt)
        if not w >> 24 & 1 and w >> 10 & 1:                      # pre- and post-index
            back = rn
    elif w & 0x3f200c00 == 0x19000000:                           # ordered, unscaled
        got, put = (1 << rt, 0) if w >> 22 & 3 else (0, 1 << rt)
    elif w & 0xff200000 == 0xd9200000:                           # tags
        if w >> 10 & 1:
            back = rn
        elif w >> 22 & 3 and not w >> 10 & 3:
            got = 1 << rt
    elif w & 0xbe800000 == 0x0c800000:                           # SIMD structures, post-index
        back = rn
    return got & ~(1 << 31), put & ~(1 << 31), back


def stepped(w):
    """The base register a load or store writes back, else None."""
    return memory_access(w)[2] if w >> 25 & 5 == 4 else None


def to_general(w):
    """Whether an instruction of the SIMD and floating-point group writes a general register."""
    if w & 0x7f20fc00 == 0x1e200000:                             # conversion, fmov
        return w >> 16 & 7 in (0, 1, 4, 5, 6)
    if w & 0x7f200000 == 0x1e000000:                             # conversion to fixed point
        return w >> 16 & 7 in (0, 1)
    return w & 0xbfe0fc00 in (0x0e003c00, 0x0e002c00)            # umov, smov


def is_call(w):
    return w >> 26 == 0x25 or w & 0xfefff000 == 0xd63f0000 or w & 0xffe0001f == 0xd4000001          # bl, blr, svc


@functools.lru_cache(maxsize=1 << 16)
def written(w):
    """The general registers an instruction writes, as a mask (bit 31, the stack pointer or nothing, may be set)."""
    group = w >> 25 & 15
    if group in (8, 9):
        return 1 << (w & 31)
    if group & 7 == 5:
        return 0 if w & 0x3fe00000 == 0x3a400000 else 1 << (w & 31)          # not the conditional compares
    if group & 5 == 4:
        got, _, back = memory_access(w)
        return got if back is None else got | 1 << back
    if group & 7 == 7:
        return 1 << (w & 31) if to_general(w) else 0
    if group in (10, 11):
        if is_call(w):
            return CALL
        if w & 0xffe00000 == 0xd5200000:                         # mrs, sysl
            return 1 << (w & 31)
    return 0       # also the words that are no instruction, and the hints that sign or check an address: it stays the same address


def sets_flags(w):
    group = w >> 25 & 15
    if group in (8, 9):
        return w & 0x3f000000 == 0x31000000 or w & 0x7f800000 == 0x72000000
    if group & 7 == 5:
        return w & 0x3f000000 == 0x2b000000 or w & 0x7f000000 == 0x6a000000 or w & 0x3fc00000 in (0x3a000000, 0x3a400000)
    if group & 7 == 7:
        return w & 0xff20fc00 == 0x1e202000 or w & 0xff200c00 == 0x1e200400         # fcmp, fccmp
    return w & 0xffffffe0 == 0xd51b4200 or is_call(w)            # msr nzcv


def copied(w):
    """The register whose value a move or a 32-bit extension passes on, else None."""
    if w & 0x7fe0ffe0 == 0x2a0003e0:                             # mov
        source = w >> 16 & 31
    elif w & 0xfffffc00 in (0x93407c00, 0xd3407c00, 0x92407c00):         # sxtw, uxtw, and with 0xffffffff
        source = w >> 5 & 31
    elif w & 0x7ffffc00 == 0x11000000:                           # add of zero: a move from or to SP
        source = w >> 5 & 31
    else:
        return None
    return source if source != 31 else None


def narrowed(w):
    """(source register, bits kept) of an instruction that passes on the low bits of a register, else None."""
    source = copied(w)
    if source is not None:
        return source, 32
    form = w & 0x7fbffc00                                        # and; uxtb, uxth (N is 0 or, for 64 bits, 1)
    if form in (0x12001c00, 0x53001c00, 0x12003c00, 0x53003c00) and w >> 5 & 31 != 31:
        return w >> 5 & 31, (w >> 10 & 63) + 1
    return None


def reshaped(w):
    """(source register, operations) of an instruction that only extends or shifts a table entry, else None.
    An operation is (signed, bits) for an extension, (None, n) for a shift left."""
    rn = w >> 5 & 31
    if w & 0xffe0ffe0 == 0xaa0003e0:
        return w >> 16 & 31, ()
    if w & 0xffe0ffe0 == 0x2a0003e0:
        return w >> 16 & 31, ((False, 32),)
    if w & 0x1f800000 == 0x13000000 and w >> 29 & 3 in (0, 2):   # bit-field move
        signed, wide = not w >> 30 & 1, w >> 31
        first, last = w >> 16 & 63, w >> 10 & 63
        cut = () if wide else ((False, 32),)
        if first == 0:
            return rn, ((signed, last + 1),) + cut
        if last < first:                                         # shift left, with the bits above cut off or extended
            return rn, ((signed, last + 1), (None, (64 if wide else 32) - first)) + cut
    return None


def reshape(value, ops):
    for signed, n in ops:
        if signed is None:
            value = value << n & M64
        else:
            value &= (1 << n) - 1
            if signed:
                value = sext(value, n) & M64
    return value


def page_of(w, pc):
    """The address an adr or adrp at `pc` gives."""
    offset = sext(w >> 5 & 0x7ffff, 19) << 2 | w >> 29 & 3
    return (pc & ~0xfff) + (offset << 12) if w >> 31 else pc + offset


def immediate(w):
    """The value an add or subtract (immediate) adds."""
    value = (w >> 10 & 0xfff) << (12 if w >> 22 & 1 else 0)
    return -value if w >> 30 & 1 else value


def branch_target(w, i):
    """The instruction number a direct branch at number `i` goes to, else None."""
    top = w >> 24
    if top >> 2 in (5, 0x25):
        return i + sext(w & 0x3ffffff, 26)
    if top == 0x54 or top & 0x7e == 0x34:
        return i + sext(w >> 5 & 0x7ffff, 19)
    if top & 0x7e == 0x36:
        return i + sext(w >> 5 & 0x3fff, 14)
    return None


# ---------------------------------------------------------------------------------------------------- one function
class Flow:
    """The words of [lo, hi) and the ways between them. `into[i]`: the branches that go to instruction i, there for every i that
    is not only reached from the one before it. `cut`: the instructions the one before never falls into. `pads`: the landing pads,
    reached with registers nobody knows."""

    def __init__(self, env, lo, hi, jumps):
        self.lo, self.hi = lo, hi
        self.words = env.words(lo, hi)
        pads = env.pads[bisect.bisect_left(env.pads, lo):bisect.bisect_left(env.pads, hi)]
        self.pads = {(a - lo) >> 2 for a in pads}
        self.jumps = [(a - lo) >> 2 for a in jumps]
        self.direct, self.cut = {}, set()
        self.work = MAX_WORK
        n = len(self.words)
        for m in BRANCHES.finditer(array.array('I', self.words).tobytes()[3::4]):
            i = m.start()
            w = self.words[i]
            target = branch_target(w, i)
            if target is not None and 0 <= target < n:
                self.direct.setdefault(target, []).append(i)
            top = w >> 24
            if top >> 2 == 5 or (top >= 0xd6 and not is_call(w)) or w & 0xffe0001f == 0xd4200000:      # b; br, ret; brk
                self.cut.add(i + 1)
        for i in sorted(self.cut):
            while i < n and self.words[i] == NOP and i not in self.direct:       # padding in front of a loop is never run
                i += 1
                self.cut.add(i)
        for i in self.cut | self.pads:
            self.direct.setdefault(i, [])
        self.set_switches({}, ())

    def set_switches(self, found, gone):
        """Add the ways of the register jumps. found: {number of a `br`: (numbers it goes to, whether they are sure)}, gone: those that
        leave the function. Targets that are not sure may be data taken for entries: they count only at the instructions of `cut`.
        One of those that nothing goes to is taken as reached from every other `br`; without any it is dead."""
        self.into = into = dict(self.direct)
        for i, (targets, sure) in found.items():
            for t in targets:
                if sure or t in self.cut:
                    into[t] = into.get(t, []) + [i]
        unknown = [i for i in self.jumps if i not in found and i not in gone]
        for i in self.cut:
            into[i] = into[i] or unknown

    def spend(self, steps):
        """Whether a search may take that many more steps."""
        self.work -= steps
        return self.work > 0

    def defs(self, r, at):
        """The instructions whose write of register r may be the last one before instruction `at` (ENTRY, UNKNOWN: see there)."""
        words, into, cut, bit = self.words, self.into, self.cut, 1 << r
        found, seen, todo, steps = set(), set(), [at], 0
        while todo:
            i = todo.pop()
            while True:
                if i in into:
                    if i in seen:
                        break
                    seen.add(i)
                    todo += into[i]
                    steps += len(into[i])
                    if i in self.pads:
                        found.add(UNKNOWN)
                    if i in cut:
                        break
                if i == 0:
                    found.add(ENTRY)
                    break
                i -= 1
                if written(words[i]) & bit:
                    found.add(i)
                    break
                steps += 1
            if steps > MAX_STEPS:
                break
        if not self.spend(steps) or steps > MAX_STEPS:
            return {UNKNOWN}
        return found or {ENTRY}                                  # code nobody is seen to enter

    def constants(self, r, at, depth=MAX_COPIES):
        """The values register r may hold before instruction `at` when all of them are constants of the code, else None."""
        out = set()
        for d in self.defs(r, at) if depth else (UNKNOWN,):
            got = self.constant(d, depth) if d >= 0 else None
            if got is None:
                return None
            out |= got
        return out

    def constant(self, d, depth=MAX_COPIES):
        """The constants instruction d may give its destination, else None."""
        w = self.words[d]
        if w & 0x1f000000 == 0x10000000:
            return {page_of(w, self.lo + 4 * d)}
        if w & 0x7f800000 == 0x52800000:                         # movz
            return {(w >> 5 & 0xffff) << (16 * (w >> 21 & 3))}
        source = copied(w)
        if source is not None:
            return self.constants(source, d, depth - 1)
        if w & 0xbf800000 == 0x91000000 and w >> 5 & 31 != 31:   # add, subtract an immediate
            got = self.constants(w >> 5 & 31, d, depth - 1)
            return got and {v + immediate(w) for v in got}
        return None

    def given(self, r):
        """Every constant address register r is given anywhere in the function."""
        out = set()
        for d, w in enumerate(self.words):
            if w & 31 == r and (w & 0x1f000000 == 0x10000000 or w & 0xbf800000 == 0x91000000):
                out |= self.constant(d) or set()
        return out

    def count(self, r, at):
        """The number of values register r may have before instruction `at` by the range checks in front of it, or None.
        Every way back must meet `compare with a constant` + `branch if higher` on the same value. `r` follows the value through its
        copies, `bits` of it count. `asked`: conditions known to hold whose compare is still to come. `known`: (register, bits,
        count) of the compares met; one holds once its register is `r`: a source of the same value. ("At most n" of a value also
        holds for its low bits.)"""
        words, into, cut = self.words, self.into, self.cut
        best, seen, todo, steps = 0, set(), [(at, r, 32, frozenset(), frozenset())], 0
        while todo:
            i, r, bits, asked, known = todo.pop()
            while True:
                if i in into:
                    key = (i, r, bits, asked, known)
                    if key in seen:
                        break
                    seen.add(key)
                    if i in self.pads:
                        return None
                    steps += len(into[i])
                    for p in into[i]:
                        w = words[p]
                        met = asked | {w & 15} if w >> 24 == 0x54 and w & 15 in (LS, LO) else asked
                        todo.append((p, r, bits, met, known))
                    if i in cut:
                        break
                steps += 1
                if i == 0:
                    return None
                i -= 1
                w = words[i]
                if w >> 24 == 0x54:
                    if (w ^ 1) & 15 in (LS, LO):
                        asked |= {(w ^ 1) & 15}
                    continue
                changed = written(w)
                if changed:
                    source = narrowed(w)
                    if changed >> r & 1:
                        if source is None:
                            return None
                        r, bits = source[0], min(bits, source[1])
                    if any(changed >> k & 1 for k, _, _ in known):
                        known = frozenset((k, b, n) if not changed >> k & 1 else (source[0], min(b, source[1]), n)
                                          for k, b, n in known if source or not changed >> k & 1)
                if asked and sets_flags(w):
                    limit = self.compared_with(w, i)
                    if limit is not None:
                        known |= {(w >> 5 & 31, 32, limit + (c == LS)) for c in asked}
                    asked = frozenset()
                counts = [n for k, b, n in known if k == r and b >= bits]
                if counts:
                    best = max(best, min(counts))
                    break
            if steps > MAX_STEPS:
                break
        return best if self.spend(steps) and steps <= MAX_STEPS and 0 < best <= MAX_COUNT else None

    def compared_with(self, w, i):
        """The constant a compare instruction at number `i` takes from its first register, else None."""
        if w & 0x7f800000 == 0x71000000:
            return -immediate(w)
        if w & 0x7fe0fc00 == 0x6b000000:
            values = self.constants(w >> 16 & 31, i)
            return max(values) if values else None
        return None
