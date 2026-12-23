# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 PKPal contributors
"""Tier 2, integer SIMD that changes the lane width: long, wide, narrow, pairs added long, across lanes, doubling products long,
carry-less products. A mnemonic ending in 2 works on the upper half of the narrow side."""
from .common import Unhandled, Vec
from .simd import immediate, lane_type, same_form, store, vectors, view

NARROW = {(8, 8), (16, 4), (32, 2)}
ACROSS = {(8, 8), (8, 16), (16, 4), (16, 8), (32, 4)}

# mnemonic without the sign letter and the 2 -> value; a and b are extended to the wide lanes with their sign, d is the old
# destination
LONG = {'addl': '{a} + {b}', 'subl': '{a} - {b}', 'abdl': 'nx::distance({a}, {b})', 'abal': '{d} + nx::distance({a}, {b})'}
WIDE = {'addw': '+', 'subw': '-'}
# p is the saturated doubled product, d the old destination
DOUBLED = {
    'sqdmull': '{p}',
    'sqdmlal': '__builtin_elementwise_add_sat({d}, {p})',
    'sqdmlsl': '__builtin_elementwise_sub_sat({d}, {p})',
}
# signs of the wide source and of the result
SATURATING = {'sqxtn': 'ss', 'uqxtn': 'uu', 'sqxtun': 'su'}


def _split(mnemonic):
    """The name without the 2, and which half (0 or 1) of the narrow side it means."""
    return (mnemonic[:-1], 1) if mnemonic.endswith('2') else (mnemonic, 0)


def _extended(v, part, kind):
    return 'nx::wide<%s, %d>(%s)' % (lane_type(v.bits, kind), part, v.name)


def _check_narrow(wide, narrow, part, scalars=frozenset()):
    """`narrow` has half the lane width of `wide` and, in the 2 forms, twice the lanes."""
    form = narrow.bits, narrow.lanes / (1 + part)
    if form not in NARROW | (set() if part else scalars) or (wide.bits, wide.lanes) != (2 * form[0], form[1]):
        raise Unhandled('arrangement')


def _store_narrow(dst, part, value):
    if part:
        return '%s = nx::with_upper<%s>(%s, %s);' % (dst.name, lane_type(dst.bits), dst.name, value)
    return store(dst, value)


class SimdLongOps:
    def i_uaddl(self, f, i, ops):
        name, part = _split(i.mnemonic)
        dst, a, b = vectors(i, ops, 3)
        same_form([a, b], {(a.bits, a.lanes)})
        _check_narrow(dst, a, part)
        return store(dst, LONG[name[1:]].format(a=_extended(a, part, name[0]), b=_extended(b, part, name[0]), d=view(dst)))

    i_uaddl2 = i_saddl = i_saddl2 = i_usubl = i_usubl2 = i_ssubl = i_ssubl2 = i_uaddl
    i_uabdl = i_uabdl2 = i_sabdl = i_sabdl2 = i_uaddl
    i_uabal = i_uabal2 = i_sabal = i_sabal2 = i_uaddl

    def i_uaddw(self, f, i, ops):
        name, part = _split(i.mnemonic)
        dst, a, b = vectors(i, ops, 3)
        same_form([dst, a], {(dst.bits, dst.lanes)})
        _check_narrow(dst, b, part)
        return store(dst, '%s %s nx::as<%s>(%s)' % (view(a), WIDE[name[1:]], lane_type(dst.bits), _extended(b, part, name[0])))

    i_uaddw2 = i_saddw = i_saddw2 = i_usubw = i_usubw2 = i_ssubw = i_ssubw2 = i_uaddw

    def i_shll(self, f, i, ops):
        part = _split(i.mnemonic)[1]
        dst, src = vectors(i, ops[:2], 2)
        _check_narrow(dst, src, part)
        return store(dst, '%s << %d' % (_extended(src, part, 'u'), immediate(ops[2], src.bits, src.bits)))

    i_shll2 = i_shll

    def i_shrn(self, f, i, ops):
        name, part = _split(i.mnemonic)
        dst, src = vectors(i, ops[:2], 2)
        _check_narrow(src, dst, part)
        shift = 'rounding_shift_right' if name == 'rshrn' else 'shift_right'
        value = 'nx::narrow<%s>(nx::%s<%d>(%s))' % (lane_type(dst.bits), shift, immediate(ops[2], 1, dst.bits), view(src))
        return _store_narrow(dst, part, value)

    i_shrn2 = i_rshrn = i_rshrn2 = i_shrn

    # the upper half of each sum or difference
    def i_addhn(self, f, i, ops):
        name, part = _split(i.mnemonic)
        dst, a, b = vectors(i, ops, 3)
        same_form([a, b], {(a.bits, a.lanes)})
        _check_narrow(a, dst, part)
        shift = 'rounding_shift_right' if name[0] == 'r' else 'shift_right'
        total = '%s %s %s' % (view(a), '-' if 'sub' in name else '+', view(b))
        return _store_narrow(dst, part, 'nx::narrow<%s>(nx::%s<%d>(%s))' % (lane_type(dst.bits), shift, dst.bits, total))

    i_addhn2 = i_subhn = i_subhn2 = i_raddhn = i_raddhn2 = i_rsubhn = i_rsubhn2 = i_addhn

    def i_sqxtn(self, f, i, ops):
        name, part = _split(i.mnemonic)
        source, result = SATURATING[name]
        dst, src = vectors(i, ops, 2)
        _check_narrow(src, dst, part, scalars={(8, 1), (16, 1), (32, 1)})
        return _store_narrow(dst, part, 'nx::saturate<%s>(%s)' % (lane_type(dst.bits, result), view(src, source)))

    i_sqxtn2 = i_uqxtn = i_uqxtn2 = i_sqxtun = i_sqxtun2 = i_sqxtn

    def i_saddlp(self, f, i, ops):
        dst, src = vectors(i, ops, 2)
        if (dst.bits, dst.lanes) != (2 * src.bits, src.lanes // 2):
            raise Unhandled('arrangement')
        value = 'nx::pair_sum(%s)' % view(src, i.mnemonic[0])
        return store(dst, '%s + %s' % (view(dst), value) if 'ada' in i.mnemonic else value)

    i_uaddlp = i_sadalp = i_uadalp = i_saddlp

    def i_umaxv(self, f, i, ops):
        dst, src = vectors(i, ops, 2)
        if dst.bits != src.bits or (src.bits, src.lanes) not in ACROSS:
            raise Unhandled('arrangement')
        kind = i.mnemonic[0]
        lanes = view(src, kind) if src.bits * src.lanes == 128 else 'nx::half<%s, 0>(%s)' % (lane_type(src.bits, kind), src.name)
        return store(dst, '__builtin_reduce_%s(%s)' % (i.mnemonic[1:4], lanes))

    i_uminv = i_smaxv = i_sminv = i_umaxv

    def i_uaddlv(self, f, i, ops):
        dst, src = vectors(i, ops, 2)
        if dst.bits != 2 * src.bits or (src.bits, src.lanes) not in ACROSS:
            raise Unhandled('arrangement')
        halves = range(src.bits * src.lanes // 64)
        return store(dst, '__builtin_reduce_add(%s)' % ' + '.join(_extended(src, part, i.mnemonic[0]) for part in halves))

    i_saddlv = i_uaddlv

    def i_sqdmull(self, f, i, ops):
        name, part = _split(i.mnemonic)
        dst, a, b = (Vec(i, op) for op in ops)
        _check_narrow(dst, a, part, scalars={(16, 1), (32, 1)})
        if b.index is None:
            same_form([a, b], {(a.bits, a.lanes)})
            factor = _extended(b, part, 's')
        elif b.bits == a.bits:
            factor = 'nx::all<%s>(%s)' % (lane_type(dst.bits, 's'), b.lane(b.index, 's'))
        else:
            raise Unhandled('element size')
        product = 'nx::doubled_product(%s, %s)' % (_extended(a, part, 's'), factor)
        return store(dst, DOUBLED[name].format(p=product, d=view(dst, 's')))

    i_sqdmull2 = i_sqdmlal = i_sqdmlal2 = i_sqdmlsl = i_sqdmlsl2 = i_sqdmull

    def i_pmull(self, f, i, ops):
        part = _split(i.mnemonic)[1]
        dst, a, b = vectors(i, ops, 3)
        same_form([a, b], {(8, 8 << part), (64, 1 << part)})
        if a.bits == 64:
            return store(dst, 'nx::carryless(%s, %s)' % (a.lane(part), b.lane(part)))
        return store(dst, 'nx::carryless_bytes(%s, %s)' % (_extended(a, part, 'u'), _extended(b, part, 'u')))

    i_pmull2 = i_pmull

    # the lower half of each product
    def i_pmul(self, f, i, ops):
        dst, a, b = regs = vectors(i, ops, 3)
        same_form(regs, {(8, 8), (8, 16)})
        lower, upper = ('nx::narrow<uint8_t>(nx::carryless_bytes(%s, %s))' % (_extended(a, part, 'u'), _extended(b, part, 'u'))
                        for part in (0, 1))
        if dst.lanes == 8:
            return store(dst, lower)
        return '%s = nx::with_upper<uint8_t>(nx::keep<8>(%s), %s);' % (dst.name, lower, upper)
