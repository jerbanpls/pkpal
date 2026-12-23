# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 PKPal contributors
"""Tier 2, floating point. Half precision computes in double: nx::widen_half is exact and keeps a signalling NaN, so the NaN
rules of the 64-bit helpers apply, and 53 bits are enough that rounding again to 11 gives the correctly rounded result."""
import struct

from capstone import arm64

from .common import VEC_NAME, Gpr, Unhandled, Vec, lanewise, vector_result

SUFFIX = {32: 'f', 64: ''}            # of a C++ constant, by lane width
# One lane of the result. {w}, {t}: the precision computed in (32 or 64, f or d); {n}, {m}: the sources; {a}: the third source of the
# scalar multiply-add, else the old destination. The last two arguments of fp_maxmin: minimum, number wins over a quiet NaN.
VALUE = {
    'fadd': 'fp_add{w}({n}, {m})', 'fsub': 'fp_sub{w}({n}, {m})', 'fabd': 'fp_abs{w}(fp_sub{w}({n}, {m}))',
    'fmul': 'fp_mul{w}({n}, {m})', 'fnmul': 'fp_neg{w}(fp_mul{w}({n}, {m}))', 'fmulx': 'nx::mulx({n}, {m})',
    'fdiv': 'fp_div{w}({n}, {m})', 'fsqrt': 'fp_sqrt{w}({n})',
    'fmax': 'fp_maxmin{w}({n}, {m}, 0, 0)', 'fmin': 'fp_maxmin{w}({n}, {m}, 1, 0)',
    'fmaxnm': 'fp_maxmin{w}({n}, {m}, 0, 1)', 'fminnm': 'fp_maxmin{w}({n}, {m}, 1, 1)',
    'fmla': 'fp_fma{w}({n}, {m}, {a})', 'fmls': 'fp_fma{w}(fp_neg{w}({n}), {m}, {a})',
    'fmadd': 'fp_fma{w}({n}, {m}, {a})', 'fmsub': 'fp_fma{w}(fp_neg{w}({n}), {m}, {a})',
    'fnmadd': 'fp_fma{w}(fp_neg{w}({n}), {m}, fp_neg{w}({a}))', 'fnmsub': 'fp_fma{w}({n}, {m}, fp_neg{w}({a}))',
    'frecpe': 'recpe_{t}({n})', 'frsqrte': 'rsqrte_{t}({n})', 'frecps': 'fp_recps{w}({n}, {m})', 'frsqrts': 'fp_rsqrts{w}({n}, {m})',
    'frintn': 'fp_frint{w}({n}, 0)', 'frintx': 'fp_frint{w}({n}, 0)', 'frinti': 'fp_frint{w}({n}, 0)',
    'frinta': 'fp_frint{w}({n}, 1)', 'frintm': 'fp_frint{w}({n}, 2)', 'frintp': 'fp_frint{w}({n}, 3)', 'frintz': 'fp_frint{w}({n}, 4)',
}
# Two neighbouring lanes to one, and all lanes to one: the operation applied to them.
PAIR = {'faddp': 'fadd', 'fmaxp': 'fmax', 'fminp': 'fmin', 'fmaxnmp': 'fmaxnm', 'fminnmp': 'fminnm'}
ACROSS = {'fmaxv': 'fmax', 'fminv': 'fmin', 'fmaxnmv': 'fmaxnm', 'fminnmv': 'fminnm'}
COMPARE = {
    'fcmeq': '{n} == {m}', 'fcmge': '{n} >= {m}', 'fcmgt': '{n} > {m}', 'fcmle': '{n} <= {m}', 'fcmlt': '{n} < {m}',
    'facge': 'fp_abs{w}({n}) >= fp_abs{w}({m})', 'facgt': 'fp_abs{w}({n}) > fp_abs{w}({m})',
}
# Bit patterns, a NaN included, so not in double. {n}: the source, {sign}: the sign bit.
BITS = {'fabs': '{n} & ~{sign}', 'fneg': '{n} ^ {sign}', 'frecpx': 'nx::recpx({n})'}
# (from, to) lane width: one narrowed lane
NARROW = {('fcvtn', 64, 32): 'fp_d2s(%s)', ('fcvtn', 32, 16): 'f32_to_half(%s)', ('fcvtxn', 64, 32): 'nx::narrow_to_odd(%s)'}
ROUNDING = {'n': 0, 'a': 1, 'm': 2, 'p': 3}       # the letter in fcvt?s and fcvt?u -> the mode of fp_frint64; z needs none


def _width(v):
    return 32 if v.bits == 32 else 64


def _real(v, k='k'):
    """Lane `k` as a number in the precision computed in."""
    return 'nx::widen_half(%s)' % v.lane(k) if v.bits == 16 else v.lane(k, 'f')


def _bits_of(v, value):
    """`value`, computed for `v`, as what its lanes hold: the view and the text."""
    return ('u', 'f64_to_half(%s)' % value) if v.bits == 16 else ('f', value)


def _lanes(dst, value):
    view, value = _bits_of(dst, value)
    return lanewise(dst, value, view)


def _apply(name, v, **operands):
    return VALUE[name].format(w=_width(v), t='f' if v.bits == 32 else 'd', **operands)


def _is_general(i, op):
    return op.type == arm64.ARM64_OP_REG and not VEC_NAME.match(i.reg_name(op.reg))


def _fraction(op, bits):
    if op.type != arm64.ARM64_OP_IMM or not 1 <= op.imm <= bits:
        raise Unhandled('fraction bits')
    return op.imm


def _condition(i):
    return i.cc - 1                    # Capstone counts from 1


class FloatOps:
    def _fp_value(self, f, i, ops):
        dst = Vec(i, ops[0])
        named = dict(zip('nma', [_real(Vec(i, op)) for op in ops[1:]]))
        named.setdefault('a', _real(dst))
        return _lanes(dst, _apply(i.mnemonic, dst, **named))

    def _fp_compare(self, f, i, ops):
        dst, n = Vec(i, ops[0]), Vec(i, ops[1])
        m = '0.0' if ops[2].type == arm64.ARM64_OP_FP else _real(Vec(i, ops[2]))
        return lanewise(dst, '-(%s)' % COMPARE[i.mnemonic].format(w=_width(n), n=_real(n), m=m))

    def _fp_bits(self, f, i, ops):
        dst, src = Vec(i, ops[0]), Vec(i, ops[1])
        return lanewise(dst, BITS[i.mnemonic].format(n=src.lane('k'), sign='0x%x' % (1 << (src.bits - 1))))

    def _fp_pairwise(self, f, i, ops):
        dst = Vec(i, ops[0])
        view = _bits_of(dst, '')[0]
        pairs = [(src, k) for src in (Vec(i, op) for op in ops[1:]) for k in range(0, src.lanes, 2)]
        return vector_result(dst, ' '.join(
            'r.%s%d[%d] = %s;' % (view, dst.bits, n, _bits_of(dst, _apply(PAIR[i.mnemonic], dst, n=_real(src, k), m=_real(src, k + 1)))[1])
            for n, (src, k) in enumerate(pairs)))

    def _fp_across(self, f, i, ops):
        dst, src = Vec(i, ops[0]), Vec(i, ops[1])
        name = ACROSS[i.mnemonic]
        if src.bits == 32:
            return vector_result(dst, 'v_fred32(&r, &%s, %d, %d);' % (src.name, 'min' in name, 'nm' in name))
        parts = [_real(src, k) for k in range(src.lanes)]
        while len(parts) > 1:                          # neighbours first, as the manual's Reduce: it decides which NaN comes out
            parts = [_apply(name, src, n=n, m=m) for n, m in zip(parts[::2], parts[1::2])]
        return _lanes(dst, parts[0])

    # Every real converts to double exactly, and so does its product with a power of two unless it overflows.
    def _fp_to_integer(self, f, i, ops):
        dst = Gpr(i, ops[0]) if _is_general(i, ops[0]) else Vec(i, ops[0])
        src = Vec(i, ops[1])
        general = isinstance(dst, Gpr)
        value = ('(double)' if src.bits == 32 else '') + _real(src, 0 if general else 'k')
        if len(ops) > 2:
            value += ' * 0x1p%d' % _fraction(ops[2], dst.bits)
        letter, sign = i.mnemonic[4:]
        if letter != 'z':
            value = 'fp_frint64(%s, %d)' % (value, ROUNDING[letter])
        value = 'f2%s%d(%s)' % (sign, max(dst.bits, 32), value)
        if dst.bits == 16:
            value = 'v_sat_%s((%sint32_t)%s, 1)' % (sign, 'u' if sign == 'u' else '', value)
        return dst.write(value) if general else lanewise(dst, value)

    def i_fcvtzs(self, f, i, ops):
        src = Vec(i, ops[1])
        if src.bits == 16 or len(ops) == 2:
            return self._fp_to_integer(f, i, ops)
        dst = Vec(i, ops[0])
        n = _fraction(ops[2], dst.bits)
        integer = 'uint' if i.mnemonic == 'fcvtzu' else 'int'
        return '%s = nx::to_fixed<%s%d_t, %d, %d>(%s);' % (dst.name, integer, dst.bits, dst.lanes, n, src.name)

    i_fcvtzu = i_fcvtzs

    def i_scvtf(self, f, i, ops):
        dst = Vec(i, ops[0])
        if dst.bits == 16:
            return self._fp_integer_to_half(i, dst, ops)
        src, n = Vec(i, ops[1]), _fraction(ops[2], dst.bits)
        # one rounding: the integer's conversion; the scaling is exact, 2^-64 is far from the subnormals
        real = 'float' if dst.bits == 32 else 'double'
        return lanewise(dst, '(%s)%s * 0x1p-%d%s' % (real, src.lane('k', i.mnemonic[0]), n, SUFFIX[dst.bits]), 'f')

    i_ucvtf = i_scvtf

    def _fp_integer_to_half(self, i, dst, ops):
        signed = i.mnemonic == 'scvtf'
        if _is_general(i, ops[1]):
            src = Gpr(i, ops[1])
            value = ('(int%d_t)' % src.bits if signed else '') + src.read
        else:
            src = Vec(i, ops[1])
            value = src.lane('k', i.mnemonic[0])
        value = '(double)' + ('nx::odd53(%s)' % value if src.bits == 64 else value)
        if len(ops) > 2:
            value += ' * 0x1p-%d' % _fraction(ops[2], src.bits)
        return _lanes(dst, value)

    def i_fcvtl(self, f, i, ops):
        dst, src = Vec(i, ops[0]), Vec(i, ops[1])
        lane = 'k + %d' % dst.lanes if i.mnemonic == 'fcvtl2' else 'k'
        if src.bits == 16:
            return lanewise(dst, 'half_to_f32(%s)' % src.lane(lane), 'f')
        return lanewise(dst, 'fp_s2d(%s)' % src.lane(lane, 'f'), 'f')

    i_fcvtl2 = i_fcvtl

    def i_fcvtn(self, f, i, ops):
        dst, src = Vec(i, ops[0]), Vec(i, ops[1])
        upper = i.mnemonic.endswith('2')
        value = NARROW[i.mnemonic.rstrip('2'), src.bits, dst.bits]
        view = 'u' if dst.bits == 16 else 'f'
        return vector_result(dst, ' '.join(
            'r.%s%d[%d] = %s;' % (view, dst.bits, k + upper * src.lanes, value % src.lane(k, 'f')) for k in range(src.lanes)), keep=upper)

    i_fcvtn2 = i_fcvtxn = i_fcvtxn2 = i_fcvtn

    def i_fcmp(self, f, i, ops):
        n = Vec(i, ops[0])
        m = '0.0' if ops[1].type == arm64.ARM64_OP_FP else _real(Vec(i, ops[1]), 0)
        return 'fcmp(c, %s, %s);' % (_real(n, 0), m)

    i_fcmpe = i_fcmp                   # differs only in the exception flags, which are not kept

    def i_fccmp(self, f, i, ops):
        return 'if (cond(c, %d)) %s else set_nzcv(c, %d);' % (_condition(i), self.i_fcmp(f, i, ops), ops[2].imm)

    i_fccmpe = i_fccmp

    def i_fcsel(self, f, i, ops):
        dst, n, m = (Vec(i, op) for op in ops)
        return lanewise(dst, 'cond(c, %d) ? %s : %s' % (_condition(i), n.lane('k'), m.lane('k')))

    def i_fmov(self, f, i, ops):
        if _is_general(i, ops[0]):
            return Gpr(i, ops[0]).write(Vec(i, ops[1]).lane(0))
        dst = Vec(i, ops[0])
        if dst.bits != 16:
            raise Unhandled('lane size')
        if ops[1].type == arm64.ARM64_OP_FP:
            return lanewise(dst, '0x%x' % struct.unpack('<H', struct.pack('<e', ops[1].fp)))
        return lanewise(dst, Gpr(i, ops[1]).read if _is_general(i, ops[1]) else Vec(i, ops[1]).lane('k'))

    # The handlers of the tables, one name per mnemonic.
    for _table, _handler in ((VALUE, _fp_value), (COMPARE, _fp_compare), (BITS, _fp_bits), (PAIR, _fp_pairwise),
                             (ACROSS, _fp_across), (['fcvt%s%s' % (r, s) for r in ROUNDING for s in 'su'], _fp_to_integer)):
        for _name in _table:
            vars()['i_' + _name] = _handler
    del _table, _handler, _name
