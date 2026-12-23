# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 PKPal contributors
"""Where the register jumps (`br`) of a module go: the targets of its jump tables, and which jumps are tail calls.

    resolve(env)         env.jt (jump tables) and env.tailbr (indirect tail calls)
    bound_dispatch(env)  env.br_plain: of the other jumps, those whose target takes no table arithmetic
    lean_tables(env)     tables read without a range check, cut to size

A compiled switch jumps to `anchor + entry`, the entry loaded by index from a constant table. Everything here works on raw
instruction words, and only on the functions that have a `br`. Register values are followed backwards over the control flow
(`codeflow.Flow`): a value counts only when every way to the jump is understood. A missing target ends the game while an extra one costs
only size, so in doubt a table lists more, or the jump stays unresolved.
"""
import bisect
import collections
import functools
import itertools
import re

from .codeflow import (ENTRY, M64, MAX_COPIES, UNKNOWN, Flow, branch_target, copied, immediate, is_call, memory_access,
                       page_of, reshape, reshaped, stepped, to_general, written)

RESULT = -3                      # a source of a value like ENTRY and UNKNOWN: what a call returned
MAX_OPEN = 1024                  # entries read from a table without a range check
MAX_BAD = 4                      # entries in a row that are no target, in such a table
MAX_ROUNDS = 8                   # passes over a function: a resolved switch shows ways that the first pass did not know
LOW_PART_WITHIN = 16             # instructions between an adrp and its low part (lean_tables)

BR = re.compile(rb'[\x00\x20\x40\x60\x80\xa0\xc0\xe0][\x00-\x03]\x1f\xd6')
CALLS = re.compile(rb'[\x94-\x97]')

# A table: its address, the bytes of an entry, what the entries are added to, how one is extended and shifted (`reshaped`), and their
# number, None without a range check.
Table = collections.namedtuple('Table', 'address size anchor ops count')


# ---------------------------------------------------------------------------------------------------- jump tables
def switch_tables(env, flow, at):
    """The jump tables of the `br` at instruction number `at` with their targets, {Table: [target]}; {} when it is no table jump."""
    return merged(added_table(env, flow, d) if d >= 0 else {} for d in jump_values(flow, flow.words[at] >> 5 & 31, at))


def merged(parts):
    """One dictionary out of several, {} when one of them is empty."""
    out = {}
    for part in parts:
        if not part:
            return {}
        out.update(part)
    return out


def jump_values(flow, r, at):
    """Flow.defs with the copies looked through, and RESULT for what a call returned."""
    out, seen, todo = set(), set(), [(r, at)]
    while todo:
        r, at = todo.pop()
        for d in flow.defs(r, at):
            source = copied(flow.words[d]) if d >= 0 else None
            if source is None:
                if d >= 0 and r == 0 and is_call(flow.words[d]):
                    d = RESULT
                elif d >= 0 and stepped(flow.words[d]) == r:
                    d = UNKNOWN
                out.add(d)
            elif d not in seen:
                seen.add(d)
                todo.append((source, d))
    return out


def added_table(env, flow, d):
    """switch_tables for the addition at instruction number d."""
    w = flow.words[d]
    rn, rm = w >> 5 & 31, w >> 16 & 31
    if w & 0xffe00000 == 0x8b000000:                             # add x, x, x{, lsl #n}
        shift = w >> 10 & 63
        ways = [(rn, rm, ((None, shift),) if shift else ())]
        if not shift:
            ways.append((rm, rn, ()))
    elif w & 0xffe00000 == 0x8b200000:                           # add x, x, w, extended{ #n}
        ways = [(rn, rm, ((bool(w >> 15 & 1), 8 << (w >> 13 & 3)), (None, w >> 10 & 7)))]
    else:
        return {}
    for anchor, entry, ops in ways:
        got = merged(read_tables(env, flow, d, anchor, load, how) for load, how in entry_loads(flow, entry, d, ops))
        if got:
            return got
    return {}


def entry_loads(flow, r, at, ops, depth=MAX_COPIES):
    """[(load by index, operations on what it loads)] when every value of r before `at` is a table entry, else []."""
    out = []
    for d in flow.defs(r, at):
        if d < 0 or not depth:
            return []
        w = flow.words[d]
        if w & 0x3f200c00 == 0x38200800 and 0 < (w >> 22 & 3) and w >> 30 != 3:
            size, opc = w >> 30, w >> 22 & 3
            how = () if opc == 1 else ((True, 8 << size),) if opc == 2 else ((True, 8 << size), (False, 32))
            out.append((d, how + ops))
            continue
        before = reshaped(w)
        more = before and entry_loads(flow, before[0], d, before[1] + ops, depth - 1)
        if not more:
            return []
        out += more
    return out


def read_tables(env, flow, d, anchor, load, ops):
    """switch_tables for the load at number `load` and the addition at d with register `anchor`."""
    w = flow.words[load]
    base, index, size = w >> 5 & 31, w >> 16 & 31, 1 << (w >> 30)
    if size > 1 and not w >> 12 & 1:                             # not scaled by the entry size
        return {}
    count = flow.count(index, load)
    tables = flow.constants(base, load)
    followed = tables is not None
    if not followed:
        if count is None:
            return {}
        tables = flow.given(base)
    anchors = flow.constants(anchor, d)
    if anchors is None and anchor == base:
        anchors = tables
    out = {}
    for address in tables:
        for start in (address,) if anchors == tables else anchors or ():
            table = Table(address, size, start, ops, count)
            targets = checked_table(env, flow, table) if count else open_table(env, flow, table)
            if targets and (followed or len(targets) == count):
                out[table] = targets
    return out


def checked_table(env, flow, table):
    return [t for t in entries(env, table, table.count) if inside(flow, t)]


def entries(env, table, count):
    """The first `count` targets of a table, fewer at the end of the module."""
    data = env.img.mem
    at = table.address - env.img.base
    if at < 0:
        return
    for o in range(at, min(at + count * table.size, len(data) - table.size + 1), table.size):
        yield table.anchor + reshape(int.from_bytes(data[o:o + table.size], 'little'), table.ops) & M64


def inside(flow, target):
    """Whether an address is an instruction of the function."""
    return flow.lo <= target < flow.hi and not target & 3 and flow.words[(target - flow.lo) >> 2] >> 27 & 3 != 0


def open_table(env, flow, table):
    """The targets of a table without a range check: up to a run of entries that are none (a value that never comes may have such an
    entry inside the table)."""
    out, bad = [], 0
    for t in entries(env, table, MAX_OPEN):
        if inside(flow, t):
            out.append(t)
            bad = 0
        else:
            bad += 1
            if bad > MAX_BAD:
                break
    return out


# ---------------------------------------------------------------------------------------------------- tail calls
def is_tail_call(env, flow, at):
    """Whether every value of the jump register is a parameter, what a call returned or a pointer loaded from memory."""
    found = jump_values(flow, flow.words[at] >> 5 & 31, at)
    return all(d in (ENTRY, RESULT) or d >= 0 and loaded_pointer(env, flow, d) for d in found)


def loaded_pointer(env, flow, d):
    """Whether instruction d loads a 64-bit pointer that is not a spilled value and not from a table of places in this function."""
    w = flow.words[d]
    base = w >> 5 & 31
    if base in (29, 31):
        return False
    if w & 0xffe00c00 == 0xf8600800:                             # by index
        tables = flow.constants(base, d)
        return not any(points_inside(env, flow, t) for t in tables or ())
    return (w & 0xffc00000 == 0xf9400000 or w & 0xffe00000 == 0xf8400000         # unsigned offset; unscaled, pre- and post-index
            or w & 0xfe400000 == 0xa8400000                                      # pair
            or w & 0xfffffc00 in (0xc8dffc00, 0xf8bfc000))                       # ldar, ldapr


def points_inside(env, flow, address):
    """Whether one of the code pointers in a row at `address` points into the function."""
    for o in range(address - env.img.base, len(env.img.mem) - 7, 8):
        p = env.img.ptr_at(o) if o >= 0 else 0
        if not env.text_lo <= p < env.text_hi:
            return False
        if flow.lo <= p < flow.hi:
            return True
    return False


# ---------------------------------------------------------------------------------------------------- the module
def whole_entries(env):
    """The function entries without those a mid-function hook made: the code before such a hook belongs to the same function."""
    hooks = env.sites['midhook']
    out, end = [], 0
    for s in env.starts:
        if s in hooks and s < end:
            continue
        out.append(s)
        end = env.extent(s)
    return out


def all_jumps(env):
    """The address of every `br` of the module, sorted."""
    text = memoryview(env.img.mem)[env.img.text_start:env.img.text_start + env.img.text_size]
    places = {env.text_lo + m.start() for m in BR.finditer(text) if not m.start() & 3} | set(env.patches)
    return sorted(a for a in places if env.word(a) & 0xfffffc1f == 0xd61f0000)


def grouped(env, jumps, starts):
    """{(start, end): [jump]} by the stretch between two of the sorted `starts` a jump is in, import stubs left out."""
    out = {}
    for a in jumps:
        i = bisect.bisect_right(starts, a)
        if i and not env.plt_symbol(starts[i - 1]):
            out.setdefault((starts[i - 1], starts[i] if i < len(starts) else env.text_hi), []).append(a)
    return out


def resolve(env):
    env.jt, env.tailbr = {}, set()
    env.open_tables = {}                                         # for lean_tables: {address of a br: {Table: [target]}}
    env.named = named_addresses(env)
    for (lo, _), jumps in grouped(env, all_jumps(env), whole_entries(env)).items():
        hi = env.extent(lo)
        jumps = [a for a in jumps if a < hi]
        flow = Flow(env, lo, hi, jumps)
        before = None
        for turn in range(MAX_ROUNDS):
            found, gone = {}, set()
            for i in flow.jumps:
                tables = switch_tables(env, flow, i)
                if tables:
                    found[i] = tables
                elif is_tail_call(env, flow, i):
                    gone.add(i)
            if (found, gone) == before:
                break
            before = found, gone
            flow.set_switches({i: ([(t - lo) >> 2 for t in cut_to_size(env, tables)], len(tables) == 1 or turn > 1)
                               for i, tables in found.items()}, gone)
        else:
            found, gone = {}, set()                              # no result that agrees with its own ways: not proven
        for i, tables in found.items():
            env.jt[lo + 4 * i] = sorted(set().union(*tables.values()))
            if any(t.count is None for t in tables):
                env.open_tables[lo + 4 * i] = tables
        env.tailbr.update(lo + 4 * i for i in gone)


def bound_dispatch(env):
    env.br_plain = set()
    rest = [a for a in all_jumps(env) if a not in env.jt and a not in env.tailbr]
    if not rest:
        return
    held = code_pointers(env)
    entered = sorted(set(whole_entries(env)) | called_addresses(env))
    for (lo, hi), jumps in grouped(env, rest, entered).items():
        env.br_plain |= plain_jumps(env, lo, hi, jumps, held)


def code_pointers(env):
    """Every value in the module's 8-byte words that may be a code address, relocated or not yet: sorted."""
    img = env.img
    lo, hi = img.text_start, img.text_start + img.text_size
    words = memoryview(img.mem)[:len(img.mem) & ~7].cast('Q')
    return sorted({img.base + q for q in words if lo <= q < hi} | {q for q in words if env.text_lo <= q < env.text_hi})


def called_addresses(env):
    """The targets of the bl instructions inside the module's code."""
    lo, size = env.img.text_start, env.img.text_size
    words = env.img.words()
    calls = (m.start() for m in CALLS.finditer(env.img.mem[lo + 3:lo + size:4]))
    return {env.text_lo + 4 * t for t in (branch_target(words[i], i) for i in calls) if 0 <= t < len(words)}


# What a value may be, as bits; registers are four bits each of one number. DATA: a constant address outside the code; PAGE: a code page
# from an adrp; CODE: a constant code address; MIXED: address arithmetic beyond that, which is how a table jump makes its target.
DATA, PAGE, CODE, MIXED = 1, 2, 4, 8


def plain_jumps(env, lo, hi, jumps, held):
    """Those of the jumps whose register is never MIXED. Forward over [lo, hi) until nothing changes: `state` holds the registers, `memory`
    what any store or vector register may hold, `at` the registers at the instructions reached by a branch, `anywhere` those at the jumps
    with unknown targets (they arrive at `doors`: branch targets and every instruction whose address the program holds), `thrown` those
    at the calls (a landing pad finds the saved ones)."""
    flow = Flow(env, lo, hi, jumps)
    steps = [value_step(env, w, lo + 4 * i) for i, w in enumerate(flow.words)]
    goes = {}
    for i, w in enumerate(flow.words):
        a = lo + 4 * i
        target = branch_target(w, i) if w >> 26 != 0x25 else None
        if target is not None:
            goes[i] = [target] if 0 <= target < len(steps) else []
        elif a in env.jt:
            goes[i] = [(t - lo) >> 2 for t in env.jt[a] if lo <= t < hi]
    unknown = {(a - lo) >> 2 for a in jumps}
    named = [page_of(w, lo + 4 * i) for i, w in enumerate(flow.words) if w & 0x9f000000 == 0x10000000]
    for places in held, env.named:
        named += places[bisect.bisect_left(places, lo):bisect.bisect_left(places, hi)]
    doors = {0, *flow.direct, *((a - lo) >> 2 for a in named)}
    at = dict.fromkeys(itertools.chain(flow.direct, *goes.values()), 0)
    memory = anywhere = thrown = 0
    mixed = set()
    before = None
    while before != (at, memory, anywhere, thrown):
        before = dict(at), memory, anywhere, thrown
        state = 0
        for i, step in enumerate(steps):
            if i in at:
                state = at[i] | (0 if i in flow.cut else state) | (thrown if i in flow.pads else 0)
                at[i] = state
            if i in doors:
                state |= anywhere
            if i in unknown:
                anywhere |= state
                if state >> 4 * (flow.words[i] >> 5 & 31) & MIXED:
                    mixed.add(lo + 4 * i)
            for t in goes.get(i, ()):
                at[t] |= state
            if step:
                state, memory = step(state, memory)
                if is_call(flow.words[i]):
                    thrown |= state
    return set(jumps) - mixed


def same(kind):
    return kind


def plus_immediate(kind):
    return kind & (DATA | MIXED) | (CODE if kind & PAGE else 0) | (MIXED if kind & CODE else 0)


def arithmetic(kind):
    return MIXED if kind else 0


def value_step(env, w, pc):
    """The effect of an instruction on plain_jumps' (registers, memory) as a function, None when it has none."""
    rd, rn, rm = w & 31, w >> 5 & 31, w >> 16 & 31
    group = w >> 25 & 15
    if group & 5 == 4:
        return memory_step(w)
    if group & 7 == 7:
        if to_general(w):
            return lambda state, memory: (with_kind(state, rd, memory), memory)
        if w & 0x7f27fc00 == 0x1e270000 or w & 0xbfe0fc00 in (0x0e000c00, 0x0e001c00):          # fmov, dup, ins from a register
            return lambda state, memory: (state, memory | kinds(state, 1 << rn))
        return None
    if w & 0x1f000000 == 0x10000000:                             # adr, adrp
        kind = DATA if not env.text_lo <= page_of(w, pc) < env.text_hi else PAGE if w >> 31 else CODE
        return lambda state, memory: (with_kind(state, rd, kind), memory)
    changed = written(w)
    if group in (10, 11):
        clear = register_bits(changed)
        return (lambda state, memory: (state & ~clear, memory)) if changed else None
    if not changed:
        return None
    rule, sources = arithmetic, 1 << rn | 1 << rm
    if copied(w) is not None:
        rule, sources = same, 1 << copied(w)
    elif w & 0x1f800000 == 0x11000000:                           # add, subtract an immediate
        rule, sources = plus_immediate, 1 << rn
    elif w & 0x1f800000 == 0x12800000:                           # move wide: only movk keeps something
        sources = 1 << rd if w >> 29 & 3 == 3 else 0
    elif w & 0x7fe00c00 == 0x1a800000:                           # csel
        rule = same
    elif group in (8, 9):                                        # the other immediates; bfm keeps bits of rd, extr has rm
        sources = 1 << rn | 1 << (rm if w & 0x1f800000 == 0x13800000 else rd)
    elif w & 0x1f000000 == 0x1b000000:                           # multiply and add
        sources |= 1 << (w >> 10 & 31)
    elif w & 0x5fe00000 == 0x5ac00000:                           # one source; the pointer signing forms also read rd
        sources = 1 << rn | 1 << rd
    return lambda state, memory: (with_kind(state, rd, rule(kinds(state, sources))), memory)


def memory_step(w):
    """value_step for loads and stores."""
    got, put, back = memory_access(w)
    if not (got or put) and back is None:
        return None
    loaded = register_bits(got)
    every = loaded // 15                                         # one bit for each register loaded
    fits = MIXED if w & 0x3a000000 == 0x38000000 and w >> 30 != 3 else 15           # less than 8 bytes are no address, at most a part of one
    index = w >> 16 & 31 if w & 0xbe800000 == 0x0c800000 else 31         # SIMD structures step by a register

    def step(state, memory):
        base = kinds(state, 1 << back) if back is not None else 0
        memory |= kinds(state, put)
        state = state & ~loaded | every * (memory & fits)
        if back is not None:
            state = with_kind(state, back, plus_immediate(base) if index == 31 else arithmetic(base | kinds(state, 1 << index)))
        return state, memory
    return step


@functools.lru_cache(maxsize=1 << 12)
def register_bits(mask):
    """The bits of plain_jumps' state for the registers of a mask."""
    return sum(15 << 4 * r for r in range(31) if mask >> r & 1)


def kinds(state, mask):
    """What the registers of a mask may be, together. The stack pointer and the zero register are never a constant address."""
    out = 0
    for r in range(31):
        if mask >> r & 1:
            out |= state >> 4 * r & 15
    return out


def with_kind(state, r, kind):
    return state if r == 31 else state & ~(15 << 4 * r) | kind << 4 * r


def lean_tables(env):
    """{address of a `br`: shorter target list} of the tables without a range check."""
    cut = {a: cut_to_size(env, tables) for a, tables in env.open_tables.items()}
    return {a: sorted(targets) for a, targets in cut.items() if 0 < len(targets) < len(env.jt[a])}


def cut_to_size(env, tables):
    """The targets of {Table: [target]}, a table without a range check only up to its end. Taken as true: it ends at the latest where the
    next address begins that the code names, and at the first entry that is no instruction of its function."""
    out = set()
    for table, targets in tables.items():
        if table.count is None:
            i = bisect.bisect_right(env.named, table.address)
            room = (env.named[i] - table.address) // table.size if i < len(env.named) else MAX_OPEN
            targets = itertools.takewhile(set(targets).__contains__, entries(env, table, min(room, MAX_OPEN)))
        out.update(targets)
    return out


def named_addresses(env):
    """The addresses that the code makes with an adrp and, soon after it, the low part in an add, a load or a store; sorted."""
    words = env.img.words()
    out = set()
    for i in [i for i, w in enumerate(words) if w & 0x9f000000 == 0x90000000]:
        r = words[i] & 31
        page = page_of(words[i], env.text_lo + 4 * i)
        for w in words[i + 1:i + 1 + LOW_PART_WITHIN]:
            if w >> 5 & 31 == r:
                if w & 0xff800000 == 0x91000000:
                    out.add(page + immediate(w))
                elif w & 0x3b000000 == 0x39000000:
                    scale = 4 if w & 0x04800000 == 0x04800000 else w >> 30           # 16 bytes: a q register
                    out.add(page + ((w >> 10 & 0xfff) << scale))
            if written(w) >> r & 1:
                break
    return sorted(out)
