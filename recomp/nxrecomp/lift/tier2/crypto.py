# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 PKPal contributors
"""Tier 2: AES, SHA-1 and SHA-256. The helpers of include/nxrecomp/cxx_crypto.h carry the instructions' names and take their
operands in the instructions' order."""
from .simd import store, vectors, view


class CryptoOps:
    def i_aesmc(self, f, i, ops):
        dst, src = vectors(i, ops, 2)
        return store(dst, 'nx::%s(%s)' % (i.mnemonic, view(src)))

    i_aesimc = i_aesmc

    # the first operand is a source as well
    def i_aese(self, f, i, ops):
        regs = vectors(i, ops, len(ops))
        return store(regs[0], 'nx::%s(%s)' % (i.mnemonic, ', '.join(view(v) for v in regs)))

    i_aesd = i_sha1su0 = i_sha1su1 = i_sha256su0 = i_sha256su1 = i_aese

    # the hash values are named q, without lanes
    def i_sha256h(self, f, i, ops):
        dst, other, words = vectors(i, ops, 3)
        return store(dst, 'nx::%s(%s, %s, %s)' % (i.mnemonic, view(dst, bits=32), view(other, bits=32), view(words)))

    i_sha256h2 = i_sha256h

    def i_sha1c(self, f, i, ops):
        dst, e, words = vectors(i, ops, 3)
        return store(dst, 'nx::%s(%s, %s, %s)' % (i.mnemonic, view(dst, bits=32), e.lane(0), view(words)))

    i_sha1p = i_sha1m = i_sha1c

    def i_sha1h(self, f, i, ops):
        dst, src = vectors(i, ops, 2)
        return store(dst, '__builtin_rotateleft32(%s, 30)' % src.lane(0))
