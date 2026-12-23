# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 PKPal contributors
"""Tier 2: the SIMD instructions named like integer ones, checksums, pointer authentication and `ic`."""
import copy

from capstone import arm64

from .common import Gpr, Unhandled, Vec, lanewise

# (mnemonic, source lane bits) -> the lane width the reversal happens in, and one such lane
REVERSE = {
    ('rev16', 8): (16, '__builtin_bswap16(%s)'),
    ('rev32', 8): (32, '__builtin_bswap32(%s)'),
    ('rev32', 16): (32, '__builtin_rotateleft32(%s, 16)'),
}
CRC_DATA = {'b': 8, 'h': 16, 'w': 32, 'x': 64}


def _relaned(v, bits):
    """The same register seen in lanes of `bits`."""
    out = copy.copy(v)
    out.bits, out.lanes = bits, v.bits * v.lanes // bits
    return out


def _mask(dst, op):
    """The immediate of a vector `orr` or `bic`, shifted, as a number of one lane."""
    if op.type != arm64.ARM64_OP_IMM or op.shift.type not in (arm64.ARM64_SFT_INVALID, arm64.ARM64_SFT_LSL):
        raise Unhandled('not a shifted immediate')
    if dst.bits not in (16, 32):
        raise Unhandled('lane size')
    return op.imm << op.shift.value


class IntegerOps:
    def i_orr(self, f, i, ops):
        dst = Vec(i, ops[0])
        return lanewise(dst, '%s | 0x%xu' % (dst.lane('k'), _mask(dst, ops[1])))

    def i_bic(self, f, i, ops):
        dst = Vec(i, ops[0])
        return lanewise(dst, '%s & 0x%xu' % (dst.lane('k'), ((1 << dst.bits) - 1) ^ _mask(dst, ops[1])))

    def i_rev32(self, f, i, ops):
        dst, src = Vec(i, ops[0]), Vec(i, ops[1])
        bits, value = REVERSE[i.mnemonic, src.bits]
        return lanewise(_relaned(dst, bits), value % _relaned(src, bits).lane('k'))

    i_rev16 = i_rev32

    def i_clz(self, f, i, ops):
        dst, src = Vec(i, ops[0]), Vec(i, ops[1])
        if src.bits > 32:
            raise Unhandled('lane size')
        # counted in 32 bits, on the lane extended to them
        lane = src.lane('k', 's' if i.mnemonic == 'cls' else 'u')
        return lanewise(dst, '%s32(%s) - %d' % (i.mnemonic, lane, 32 - src.bits))

    i_cls = i_clz

    def i_rbit(self, f, i, ops):
        dst, src = Vec(i, ops[0]), Vec(i, ops[1])
        if src.bits != 8:
            raise Unhandled('lane size')
        return lanewise(dst, '__builtin_bitreverse8(%s)' % src.lane('k'))

    def i_crc32b(self, f, i, ops):
        dst, crc, data = (Gpr(i, op) for op in ops)
        return dst.write('nx::%s<uint%d_t>(%s, %s)' % (i.mnemonic[:-1], CRC_DATA[i.mnemonic[-1]], crc.read, data.read))

    i_crc32h = i_crc32w = i_crc32x = i_crc32cb = i_crc32ch = i_crc32cw = i_crc32cx = i_crc32b

    # Lifted code is never built from guest memory at run time, and no guest pointer ever carries a signature.
    def i_ic(self, f, i, ops):
        return ';'

    i_xpaci = i_xpacd = i_ic
    i_pacia = i_pacib = i_pacda = i_pacdb = i_paciza = i_pacizb = i_pacdza = i_pacdzb = i_ic
    i_autia = i_autib = i_autda = i_autdb = i_autiza = i_autizb = i_autdza = i_autdzb = i_ic

    def i_dc(self, f, i, ops):
        """Data cache clean by address, the forms user mode has; the memory of lifted code is coherent."""
        if i.op_str.split(',')[0] not in ('cvac', 'cvau', 'cvap', 'civac'):
            raise Unhandled('cache operation')
        return ';'

    def i_pacga(self, f, i, ops):
        return Gpr(i, ops[0]).write('0')
