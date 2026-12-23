# SPDX-License-Identifier: GPL-3.0-or-later
"""Tier 2 of the instruction lifter: Capstone-driven emitters, for what tier 1 (lift/a64.py) does not decode.

Tier2.lift(fn, w, pc) -> one statement for the instruction word w at address pc, or raises Unimpl. Branches are never seen
here: tier 1 handles every branch.
"""
import struct

import capstone

from ..a64 import Unimpl
from .atomics import AtomicOps
from .common import Unhandled
from .crypto import CryptoOps
from .floating import FloatOps
from .integer import IntegerOps
from .memory import MemoryOps
from .simd import SimdOps
from .simd_long import SimdLongOps


class Tier2(AtomicOps, CryptoOps, FloatOps, IntegerOps, MemoryOps, SimdOps, SimdLongOps):
    """Takes a word apart with Capstone and hands it to the part that has a method i_MNEMONIC ('.' as '_')."""
    _shared = None

    @classmethod
    def shared(cls):
        """The one object of the process: opening Capstone and collecting the methods is done once."""
        if cls._shared is None:
            cls._shared = cls()
        return cls._shared

    def __init__(self):
        self._capstone = capstone.Cs(capstone.CS_ARCH_ARM64, capstone.CS_MODE_ARM)
        self._capstone.detail = True
        self._emitters = {name[2:]: getattr(self, name) for name in dir(self) if name.startswith('i_')}

    def lift(self, fn, w, pc):
        i = next(self._capstone.disasm(struct.pack('<I', w), pc, 1), None)
        if i is None:
            raise Unimpl('undecodable')
        mnemonic = i.mnemonic
        emit = self._emitters.get(mnemonic.replace('.', '_'))
        try:
            if emit:
                return emit(fn, i, i.operands)
            if self.LSE.match(mnemonic):
                return self.lse(i, i.operands)
        except Unhandled as e:
            raise Unimpl('t2:%s:%s' % (mnemonic, e)) from e
        except (IndexError, KeyError, AttributeError, ValueError, TypeError) as e:   # an operand shape no part planned for
            raise Unimpl('t2:%s:decode-%s' % (mnemonic, type(e).__name__)) from e
        raise Unimpl('t2:' + mnemonic)
