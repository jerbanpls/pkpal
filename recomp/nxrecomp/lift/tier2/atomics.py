# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 PKPal contributors
"""Tier 2: the atomics of ARMv8.1 (LSE).

Every form is one sequentially consistent host atomic, also those that ask for less: the ordered loads and stores of ctx.h
count on such neighbours, and it costs no extra instruction on x86-64 or arm64. (x86-64 has no atomic minimum and maximum: there
the compiler makes a compare-and-swap loop.)"""
import re

from .common import Gpr, Unhandled
from .memory import base_register

_ORDER = '__ATOMIC_SEQ_CST'
_FETCH = {'add': 'fetch_add', 'set': 'fetch_or', 'clr': 'fetch_and', 'eor': 'fetch_xor', 'swp': 'exchange_n',
          'smax': 'fetch_max', 'smin': 'fetch_min', 'umax': 'fetch_max', 'umin': 'fetch_min'}


class AtomicOps:
    LSE = re.compile(r'(?:(?P<cas>casp?)|ld(?P<ld>add|set|clr|eor|[su]max|[su]min)|(?P<swp>swp))a?l?(?P<size>[bh]?)$'
                     r'|st(?P<st>add|set|clr|eor|[su]max|[su]min)l?(?P<st_size>[bh]?)$')

    def lse(self, i, ops):
        form = self.LSE.match(i.mnemonic)
        *regs, mem = ops
        regs = [Gpr(i, op) for op in regs]
        if len(regs) != (1 if form['st'] else 4 if form['cas'] == 'casp' else 2) or mem.mem.disp or i.writeback:
            raise Unhandled('operands')
        bits = {'b': 8, 'h': 16}.get(form['size'] or form['st_size'], regs[0].bits)
        base = base_register(i, mem).read
        if form['cas'] == 'casp':
            return _compare_and_swap_pair(regs, base)
        op = form['ld'] or form['swp'] or form['st']
        kind = f'int{bits}_t' if op in ('smax', 'smin') else f'uint{bits}_t'         # decides how minimum and maximum compare
        address = f'({kind} *)(uintptr_t)({base})'
        first = f'({kind}){"~" if op == "clr" else ""}{regs[0].read}'
        if form['cas']:
            return (f'{{ {kind} old = {first}; '
                    f'__atomic_compare_exchange_n({address}, &old, ({kind}){regs[1].read}, 0, {_ORDER}, {_ORDER}); '
                    f'{regs[0].write("old")} }}')
        update = f'__atomic_{_FETCH[op]}({address}, {first}, {_ORDER})'
        if form['st']:
            return update + ';'
        return regs[1].write(update if kind[0] == 'u' else f'(uint{bits}_t){update}')


def _compare_and_swap_pair(regs, base):
    """CASP: two registers are one value of twice their size, the first the lower half."""
    bits = regs[0].bits
    pair = 'unsigned __int128' if bits == 64 else 'uint64_t'
    expected, desired = (f'({pair}){high.read} << {bits} | {low.read}' for low, high in (regs[:2], regs[2:]))
    return (f'{{ {pair} old = {expected}; '
            f'__atomic_compare_exchange_n(({pair} *)(uintptr_t)({base}), &old, {desired}, 0, {_ORDER}, {_ORDER}); '
            f'{regs[0].write("old")} {regs[1].write(f"old >> {bits}")} }}')
