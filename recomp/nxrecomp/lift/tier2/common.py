# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 PKPal contributors
"""What every tier-2 handler shares: operands as C++ text, and the two statement shapes that write a vector register."""
import re

from capstone import arm64


class Unhandled(Exception):
    """A form tier 2 does not translate. The text becomes part of a C string: printable ASCII, no backslash."""


GPR_NAME = re.compile(r'([wx])(\d+)$')
GPR_SPECIAL = {'sp': (64, 31), 'wsp': (32, 31), 'xzr': (64, None), 'wzr': (32, None), 'fp': (64, 29), 'lr': (64, 30)}
VEC_NAME = re.compile(r'([bhsdqv])(\d+)$')
SCALAR_BITS = {'b': 8, 'h': 16, 's': 32, 'd': 64, 'q': 128}
ARRANGEMENT = {getattr(arm64, 'ARM64_VAS_%d%s' % (lanes, size.upper())): (bits, lanes)
               for size, bits, counts in (('b', 8, (1, 4, 8, 16)), ('h', 16, (1, 2, 4, 8)), ('s', 32, (1, 2, 4)),
                                          ('d', 64, (1, 2)), ('q', 128, (1,)))
               for lanes in counts}
VIEWS = {'u': (8, 16, 32, 64), 's': (8, 16, 32, 64), 'f': (32, 64)}


def _register(i, op):
    name = i.reg_name(op.reg) if op.type == arm64.ARM64_OP_REG else None
    if name is None:
        raise Unhandled('operand is not a register')
    return name


class Gpr:
    """A general register: `bits`, `number` (31 = SP, None = the zero register), and its value as text in `read`."""

    def __init__(self, i, op):
        name = _register(i, op)
        m = GPR_NAME.match(name)
        if m:
            self.bits, self.number = 64 if m[1] == 'x' else 32, int(m[2])
        elif name in GPR_SPECIAL:
            self.bits, self.number = GPR_SPECIAL[name]
        else:
            raise Unhandled('%s is not a general register' % name)
        self.read = '(uint%d_t)%s' % (self.bits, '0' if self.number is None else 'c->x[%d]' % self.number)

    def write(self, value):
        """One statement that stores `value`, cut to the register's width and zero-extended."""
        if self.number is None:
            return '(void)(%s);' % value
        return 'c->x[%d] = (uint%d_t)(%s);' % (self.number, self.bits, value)


class Vec:
    """A SIMD and floating-point register: `name`, `number`, `bits` per lane, `lanes`, `index` (by-element operands only)."""

    def __init__(self, i, op):
        name = _register(i, op)
        m = VEC_NAME.match(name)
        if not m:
            raise Unhandled('%s is not a vector register' % name)
        self.number = int(m[2])
        self.name = 'c->v[%d]' % self.number
        self.index = op.vector_index if op.vector_index >= 0 else None
        if op.vas:
            self.bits, self.lanes = ARRANGEMENT[op.vas]
        elif m[1] in SCALAR_BITS:
            self.bits, self.lanes = SCALAR_BITS[m[1]], 1
        elif self.index is not None and '.d[' in i.op_str:        # Capstone gives no arrangement for this one element size
            self.bits, self.lanes = 64, 1
        else:
            raise Unhandled('%s without an arrangement' % name)

    def lane(self, k, kind='u', bits=None):
        """Lane `k` (a number or an expression) as text; a by-element operand gives its own lane."""
        bits = bits or self.bits
        if bits not in VIEWS[kind]:
            raise Unhandled('no %s%d lanes' % (kind, bits))
        return '%s.%s%d[%s]' % (self.name, kind, bits, k if self.index is None else self.index)


def vector_result(dst, body, keep=False):
    """`body` fills the V128 `r`, which starts as zeros (`keep`: as the old value of `dst`); then `dst` gets it."""
    return '{ V128 r = %s; %s %s = r; }' % (dst.name if keep else 'V128{}', body, dst.name)


# At the -O1 of the lifted code clang neither vectorizes nor unrolls these loops by itself; asked to, it makes host vector code.
LANE_LOOP = '_Pragma("clang loop vectorize(enable)") for (int k = 0; k < %d; k++) r.%s%d[k] = %s;'


def lanewise(dst, value, kind='u', keep=False):
    """Every lane `k` of `dst` becomes the expression `value`, which may use `k`."""
    if dst.bits not in VIEWS[kind]:
        raise Unhandled('no %s%d lanes' % (kind, dst.bits))
    return vector_result(dst, LANE_LOOP % (dst.lanes, kind, dst.bits, value), keep)
