# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 PKPal contributors
"""Tier 2: load-acquire (RCpc), unscaled ordered and unprivileged loads and stores, single and replicated structures,
tag stores."""
import collections

from capstone.arm64 import ARM64_OP_IMM, ARM64_OP_MEM, ARM64_OP_REG

from .common import Gpr, Unhandled, Vec


_Register = collections.namedtuple('_Register', 'type reg')         # what common.Gpr reads of an operand


def base_register(i, op):
    """The base of the memory operand `op` as a Gpr."""
    if op.type != ARM64_OP_MEM or op.mem.index:
        raise Unhandled('address form')
    return Gpr(i, _Register(ARM64_OP_REG, op.mem.base))


def offset(text, disp):
    return f'{text} {"-" if disp < 0 else "+"} {abs(disp)}' if disp else text


def _load(function, bits=None, signed=False):
    """A load through a function named after its width (`%d`), without write-back. bits: None = those of the register."""
    def handler(self, f, i, ops):
        dst, mem = ops
        if i.writeback:
            raise Unhandled('write-back')
        dst = Gpr(i, dst)
        width = bits or dst.bits
        value = f'{function % width}({offset(base_register(i, mem).read, mem.mem.disp)})'
        return dst.write(f'(int{width}_t){value}' if signed else value)
    return handler


def _store(function, bits=None):
    def handler(self, f, i, ops):
        src, mem = ops
        if i.writeback:
            raise Unhandled('write-back')
        src = Gpr(i, src)
        width = bits or src.bits
        return f'{function % width}({offset(base_register(i, mem).read, mem.mem.disp)}, (uint{width}_t){src.read});'
    return handler


def _structure(i, ops, count):
    """(registers, base, statement that writes the base back) of a structure access of `count` registers. An immediate
    post-index has no operand of its own in Capstone; it is always the number of bytes accessed."""
    regs, mem, post = [Vec(i, op) for op in ops[:count]], ops[count], ops[count + 1:]
    base = base_register(i, mem)
    if mem.mem.disp or len(post) > 1 or (post and not i.writeback):
        raise Unhandled('address form')
    if not i.writeback:
        return regs, base, ''
    step = Gpr(i, post[0]).read if post else count * regs[0].bits // 8
    return regs, base, base.write(f'a + {step}') + ' '


def _lane(regs, k):
    """Lane text of register k of a one-lane list; Capstone gives the lane number with the last register only."""
    index = regs[-1].index
    if index is None:
        raise Unhandled('whole registers')
    return regs[k].lane(index)


def _load_lane(count):
    def handler(self, f, i, ops):
        regs, base, back = _structure(i, ops, count)
        bits = regs[0].bits
        loads = ' '.join(f'uint{bits}_t e{k} = rd{bits}(a + {k * bits // 8});' for k in range(count))
        sets = ' '.join(f'{_lane(regs, k)} = e{k};' for k in range(count))
        return f'{{ uint64_t a = {base.read}; {loads} {back}{sets} }}'
    return handler


def _store_lane(count):
    def handler(self, f, i, ops):
        regs, base, back = _structure(i, ops, count)
        bits = regs[0].bits
        stores = ' '.join(f'wr{bits}(a + {k * bits // 8}, {_lane(regs, k)});' for k in range(count))
        return f'{{ uint64_t a = {base.read}; {stores} {back}}}'
    return handler


def _load_replicated(count):
    def handler(self, f, i, ops):
        regs, base, back = _structure(i, ops, count)
        bits, lanes = regs[0].bits, regs[0].lanes
        ones = sum(1 << at for at in range(0, 64, bits))          # copies an element over 64 bits
        loads = ' '.join(f'uint64_t e{k} = rd{bits}(a + {k * bits // 8}) * {ones:#x}ull;' for k in range(count))
        sets = ' '.join(f'{r.name}.u64[0] = e{k}; {r.name}.u64[1] = {f"e{k}" if bits * lanes == 128 else 0};' for k, r in enumerate(regs))
        return f'{{ uint64_t a = {base.read}; {loads} {back}{sets} }}'
    return handler


def _store_tag(self, f, i, ops):
    """Tags are not modelled: only the write-back of the base is left."""
    base, before, after = _tag_address(i, ops)
    return base.write(offset(base.read, before + after)) if i.writeback else ';'


def _store_tag_zero(granules):
    """The same with the memory of the tags, 16 bytes each, set to zero."""
    def handler(self, f, i, ops):
        base, before, after = _tag_address(i, ops)
        stores = ' '.join(f'wr64({offset("a", at)}, 0);' for at in range(0, 16 * granules, 8))
        back = base.write(offset('a', after)) + ' ' if i.writeback else ''
        return f'{{ uint64_t a = {offset(base.read, before)}; {stores} {back}}}'
    return handler


def _tag_address(i, ops):
    """(base, amount added to it before the access, amount added after it) of a tag store."""
    mem, post = ops[1], ops[2:]
    if post and (post[0].type != ARM64_OP_IMM or not i.writeback):
        raise Unhandled('address form')
    return base_register(i, mem), mem.mem.disp, post[0].imm if post else 0


class MemoryOps:
    i_ldapr = i_ldapur = _load('nx::ld_acq<uint%d_t>')
    i_ldaprb = i_ldapurb = _load('nx::ld_acq<uint%d_t>', 8)
    i_ldaprh = i_ldapurh = _load('nx::ld_acq<uint%d_t>', 16)
    i_ldapursb = _load('nx::ld_acq<uint%d_t>', 8, signed=True)
    i_ldapursh = _load('nx::ld_acq<uint%d_t>', 16, signed=True)
    i_ldapursw = _load('nx::ld_acq<uint%d_t>', 32, signed=True)
    i_stlur = _store('stlr%d')
    i_stlurb = _store('stlr%d', 8)
    i_stlurh = _store('stlr%d', 16)
    i_ldtr = _load('rd%d')
    i_ldtrb = _load('rd%d', 8)
    i_ldtrh = _load('rd%d', 16)
    i_ldtrsb = _load('rd%d', 8, signed=True)
    i_ldtrsh = _load('rd%d', 16, signed=True)
    i_ldtrsw = _load('rd%d', 32, signed=True)
    i_sttr = _store('wr%d')
    i_sttrb = _store('wr%d', 8)
    i_sttrh = _store('wr%d', 16)
    i_ld3 = _load_lane(3)
    i_st3 = _store_lane(3)
    i_ld2r = _load_replicated(2)
    i_ld3r = _load_replicated(3)
    i_ld4r = _load_replicated(4)
    i_stg = i_st2g = _store_tag
    i_stzg = _store_tag_zero(1)
    i_stz2g = _store_tag_zero(2)
