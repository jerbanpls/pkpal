# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 PKPal contributors
"""Tier 2, integer SIMD per lane: arithmetic, compares with zero, pairs, shifts. A result is one expression on the host vectors
of include/nxrecomp/cxx_simd.h; the tables hold the expressions. Also what simd_long.py and crypto.py share."""
from capstone import arm64

from .common import Unhandled, Vec, lanewise

# forms, as (lane bits, lanes)
B_TO_S = {(8, 8), (8, 16), (16, 4), (16, 8), (32, 2), (32, 4)}
B_TO_D = B_TO_S | {(64, 2)}
H_AND_S = {(16, 4), (16, 8), (32, 2), (32, 4)}
SCALAR_D = {(64, 1)}
SCALARS = {(8, 1), (16, 1), (32, 1), (64, 1)}


def lane_type(bits, kind='u'):
    return '%sint%d_t' % ('u' if kind == 'u' else '', bits)


def view(v, kind='u', bits=None):
    """The register as a host vector; a by-element operand fills it with its lane."""
    if v.index is not None:
        return 'nx::all<%s>(%s)' % (lane_type(v.bits, kind), v.lane(v.index, kind))
    return 'nx::as<%s>(%s)' % (lane_type(bits or v.bits, kind), v.name)


def store(dst, value):
    """`dst` becomes the vector or number `value`, cut to the bytes the form has."""
    return '%s = nx::keep<%d>(%s);' % (dst.name, dst.bits * dst.lanes // 8, value)


def vectors(i, ops, count):
    """All operands, which must be exactly `count` whole vector registers."""
    if len(ops) != count:
        raise Unhandled('operand count')
    out = [Vec(i, op) for op in ops]
    if any(v.index is not None for v in out):
        raise Unhandled('by element')
    return out


def same_form(regs, forms):
    form = regs[0].bits, regs[0].lanes
    if form not in forms or any((v.bits, v.lanes) != form for v in regs):
        raise Unhandled('arrangement')


def immediate(op, low, high):
    if op.type != arm64.ARM64_OP_IMM or op.shift.type != arm64.ARM64_SFT_INVALID or not low <= op.imm <= high:
        raise Unhandled('immediate')
    return op.imm


# mnemonic without the sign letter -> value; a and b are signed or unsigned as the letter says, d (the old destination) is unsigned
PER_LANE = {
    'hadd': 'nx::halving_add({a}, {b})',
    'rhadd': 'nx::rounding_halving_add({a}, {b})',
    'hsub': 'nx::halving_sub({a}, {b})',
    'max': '__builtin_elementwise_max({a}, {b})',
    'min': '__builtin_elementwise_min({a}, {b})',
    'abd': 'nx::distance({a}, {b})',
    'aba': '{d} + nx::distance({a}, {b})',
}
PAIRWISE = {
    'addp': '{even} + {odd}',
    'maxp': '__builtin_elementwise_max({even}, {odd})',
    'minp': '__builtin_elementwise_min({even}, {odd})',
}
WITH_ZERO = {'cmlt': '<', 'cmle': '<=', 'cmgt': '>', 'cmge': '>='}
# from one source; o is the old destination in the sign the source does not have
SATURATING = {
    'sqneg': '__builtin_elementwise_sub_sat(nx::all<{t}>(0), {s})',
    'sqabs': '__builtin_elementwise_max({s}, __builtin_elementwise_sub_sat(nx::all<{t}>(0), {s}))',
    'suqadd': 'nx::add_other_sign({o}, {s})',
    'usqadd': 'nx::add_other_sign({o}, {s})',
}
# the lowest operand with an estimate has one of the bits from this one up; the helpers of fpexact.h give its top nine bits
ESTIMATE = {'urecpe': (31, 'recip_estimate'), 'ursqrte': (30, 'recip_sqrt_estimate')}
# to the right by n (1 to the lane width); s is the source, signed or unsigned
SHIFT_RIGHT = {
    'sra': '{d} + nx::shift_right<{n}>({s})',
    'rsra': '{d} + nx::rounding_shift_right<{n}>({s})',
    'rshr': 'nx::rounding_shift_right<{n}>({s})',
}
# by register: rounding, saturating, and whether there are scalars other than d
SHIFT_BY_REGISTER = {
    'shl': ('false', 'false', False),
    'rshl': ('true', 'false', False),
    'qshl': ('false', 'true', True),
    'qrshl': ('true', 'true', True),
}


class SimdOps:
    def i_shadd(self, f, i, ops):
        dst, a, b = regs = vectors(i, ops, 3)
        same_form(regs, B_TO_S)
        kind = i.mnemonic[0]
        return store(dst, PER_LANE[i.mnemonic[1:]].format(a=view(a, kind), b=view(b, kind), d=view(dst)))

    i_uhadd = i_srhadd = i_urhadd = i_shsub = i_uhsub = i_shadd
    i_smax = i_umax = i_smin = i_umin = i_sabd = i_uabd = i_saba = i_uaba = i_shadd

    def i_mls(self, f, i, ops):
        dst, a, b = regs = vectors(i, ops, 3)
        same_form(regs, B_TO_S)
        return store(dst, '%s - %s * %s' % (view(dst), view(a), view(b)))

    def _pairwise(self, i, ops, name, kind, forms):
        dst, a, b = regs = vectors(i, ops, 3)
        same_form(regs, forms)
        size = dst.bits * dst.lanes // 8
        even, odd = ('nx::every_other<%d, %d>(%s, %s)' % (size, n, view(a, kind), view(b, kind)) for n in (0, 1))
        return store(dst, PAIRWISE[name].format(even=even, odd=odd))

    def i_smaxp(self, f, i, ops):
        return self._pairwise(i, ops, i.mnemonic[1:], i.mnemonic[0], B_TO_S)

    i_umaxp = i_sminp = i_uminp = i_smaxp

    def i_addp(self, f, i, ops):
        if len(ops) != 2:
            return self._pairwise(i, ops, 'addp', 'u', B_TO_D)
        dst, src = vectors(i, ops, 2)
        same_form([dst], SCALAR_D)
        same_form([src], {(64, 2)})
        return store(dst, '__builtin_reduce_add(%s)' % view(src))

    def i_cmlt(self, f, i, ops):
        dst, src = regs = vectors(i, ops[:2], 2)
        same_form(regs, B_TO_D | SCALAR_D)
        for op in ops[2:]:
            immediate(op, 0, 0)
        return store(dst, '%s %s 0' % (view(src, 's'), WITH_ZERO[i.mnemonic]))

    i_cmle = i_cmgt = i_cmge = i_cmlt

    def i_sqneg(self, f, i, ops):
        dst, src = regs = vectors(i, ops, 2)
        same_form(regs, B_TO_D | SCALARS)
        kind, other = 'us' if i.mnemonic == 'suqadd' else 'su'
        value = SATURATING[i.mnemonic].format(s=view(src, kind), o=view(dst, other), t=lane_type(src.bits, kind))
        return store(dst, value)

    i_sqabs = i_suqadd = i_usqadd = i_sqneg

    def i_urecpe(self, f, i, ops):
        dst, src = regs = vectors(i, ops, 2)
        same_form(regs, {(32, 2), (32, 4)})
        lowest, estimate = ESTIMATE[i.mnemonic]
        lane = src.lane('k')
        return lanewise(dst, '%s >> %d ? %s(%s >> 23) << 23 : 0xffffffffu' % (lane, lowest, estimate, lane))

    i_ursqrte = i_urecpe

    def i_sqdmulh(self, f, i, ops):
        dst, a, b = regs = [Vec(i, op) for op in ops]
        if b.index is None:
            same_form(regs, H_AND_S | {(16, 1), (32, 1)})
        else:
            same_form([dst, a], H_AND_S | {(16, 1), (32, 1)})
            if b.bits != dst.bits:
                raise Unhandled('element size')
        rounding = 'true' if i.mnemonic == 'sqrdmulh' else 'false'
        return store(dst, 'nx::doubling_high<%s>(%s, %s)' % (rounding, view(a, 's'), view(b, 's')))

    i_sqrdmulh = i_sqdmulh

    def i_ssra(self, f, i, ops):
        dst, src = regs = vectors(i, ops[:2], 2)
        same_form(regs, B_TO_D | SCALAR_D)
        n = immediate(ops[2], 1, dst.bits)
        return store(dst, SHIFT_RIGHT[i.mnemonic[1:]].format(d=view(dst), s=view(src, i.mnemonic[0]), n=n))

    i_usra = i_srsra = i_ursra = i_srshr = i_urshr = i_ssra

    def i_sli(self, f, i, ops):
        dst, src = regs = vectors(i, ops[:2], 2)
        same_form(regs, B_TO_D | SCALAR_D)
        side, low = ('left', 0) if i.mnemonic == 'sli' else ('right', 1)
        n = immediate(ops[2], low, low + dst.bits - 1)
        return store(dst, 'nx::insert_%s<%d>(%s, %s)' % (side, n, view(dst), view(src)))

    i_sri = i_sli

    def i_sshl(self, f, i, ops):
        kind, (rounding, saturating, scalars) = i.mnemonic[0], SHIFT_BY_REGISTER[i.mnemonic[1:]]
        dst, src, count = regs = vectors(i, ops, 3)
        same_form(regs, B_TO_D | (SCALARS if scalars else SCALAR_D))
        return store(dst, 'nx::shift_by<%s, %s>(%s, nx::shift_counts<%s>(%s))' % (
            rounding, saturating, view(src, kind), lane_type(src.bits, kind), count.name))

    i_ushl = i_srshl = i_urshl = i_sqrshl = i_uqrshl = i_sshl

    def i_sqshl(self, f, i, ops):
        if ops[2].type != arm64.ARM64_OP_IMM:
            return self.i_sshl(f, i, ops)
        dst, src = regs = vectors(i, ops[:2], 2)
        same_form(regs, B_TO_D | SCALARS)
        n = immediate(ops[2], 0, dst.bits - 1)
        return store(dst, 'nx::shift_left<true>(%s, nx::all<%s>(%d))' % (view(src, i.mnemonic[0]), lane_type(src.bits, 's'), n))

    i_uqshl = i_sqshl

    def i_sqshlu(self, f, i, ops):
        dst, src = regs = vectors(i, ops[:2], 2)
        same_form(regs, B_TO_D | SCALARS)
        n, signed = immediate(ops[2], 0, dst.bits - 1), lane_type(src.bits, 's')
        positive = 'nx::as<%s>(__builtin_elementwise_max(%s, nx::all<%s>(0)))' % (lane_type(dst.bits), view(src, 's'), signed)
        return store(dst, 'nx::shift_left<true>(%s, nx::all<%s>(%d))' % (positive, signed, n))
