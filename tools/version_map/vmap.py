# SPDX-License-Identifier: GPL-3.0-or-later
"""Address map between two builds of the game's main (developer tool; needs both decrypted mains, never ships game data).

    python -I tools/version_map/vmap.py build OLD_MAIN NEW_MAIN OUT.pickle      match functions and data, save the map
    python -I tools/version_map/vmap.py stats MAP.pickle                        how much matched, by stage
    python -I tools/version_map/vmap.py query MAP.pickle ADDR...                old address (main offset or 0x71... absolute) -> new
    python -I tools/version_map/vmap.py rquery MAP.pickle ADDR...               new address -> old

Functions come from both mains' .eh_frame (the lifter's own FDE list). Matching, strongest first:
  1. exact:  same body once branch, ADRP/ADR, literal and :lo12: immediates are masked, unique in both builds
  2. shape:  same length and same opcode skeleton (every immediate masked), unique in both
  3. calls:  the BL targets of two matched functions of the same skeleton, position by position
  4. order:  functions between two matched neighbours, in link order, by skeleton similarity
An address inside a function maps through an alignment of the two bodies; a data address maps through the ADRP pairs of matched
functions (exact when one of them names it, else from the nearest named address below, marked 'near').
"""
import difflib
import os
import pickle
import struct
import sys
from bisect import bisect_left, bisect_right
from collections import Counter, defaultdict

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, '..', '..', 'recomp'))
from nxrecomp.image import Image   # noqa: E402
from nxrecomp.eh import all_fdes   # noqa: E402

BASE = 0x7100000000


def sext(v, n):
    return v - (1 << n) if v & (1 << (n - 1)) else v


def is_adrp(w):
    return (w & 0x9F000000) == 0x90000000


def adrp_page(w, pc):
    imm = ((w >> 29) & 3) | (((w >> 5) & 0x7FFFF) << 2)
    return (pc & ~0xFFF) + (sext(imm, 21) << 12)


def lo12_user(w):
    """(rn, rd, imm, kind) when w adds an unsigned 12-bit offset to a base register (ADD imm, LDR/STR unsigned imm), else None."""
    if (w & 0x7F800000) == 0x11000000:                      # ADD (immediate), 32/64, no shift
        return (w >> 5) & 31, w & 31, (w >> 10) & 0xFFF, 'add'
    if (w & 0x3B000000) == 0x39000000:                      # LDR/STR (unsigned immediate), any size incl. SIMD
        size = (w >> 30) & 3
        if w & 0x04000000 and ((w >> 23) & 1):               # 128-bit SIMD (opc bit 1 with V)
            size = 4
        return (w >> 5) & 31, w & 31, ((w >> 10) & 0xFFF) << size, 'mem'
    return None


def is_bl(w):
    return (w & 0xFC000000) == 0x94000000


def is_b(w):
    return (w & 0xFC000000) == 0x14000000


def branch_target(w, pc):
    return pc + (sext(w & 0x3FFFFFF, 26) << 2)


def mask_exact(w):
    if (w & 0x1F000000) == 0x10000000:                       # ADR / ADRP
        return w & 0x9F00001F
    if (w & 0x7C000000) == 0x14000000:                       # B / BL
        return w & 0xFC000000
    if (w & 0xFF000010) == 0x54000000:                       # B.cond
        return w & 0xFF00001F
    if (w & 0x7E000000) == 0x34000000:                       # CBZ / CBNZ
        return w & 0xFF00001F
    if (w & 0x7E000000) == 0x36000000:                       # TBZ / TBNZ
        return w & 0xFFF8001F
    if (w & 0x3B000000) == 0x18000000:                       # LDR (literal)
        return w & 0xFF00001F
    return w


def skeleton(w):
    """Opcode class only: registers and immediates gone (a coarse key that survives moved data and changed constants)."""
    return mask_exact(w) & 0xFFC00000


class Module:
    def __init__(self, path):
        data = open(path, 'rb').read()
        self.img = Image.from_nso(data, BASE)
        self.mem = self.img.mem
        self.build_id = self.img.meta['build_id']
        fdes, _ = all_fdes(self.img)
        t0, tn = self.img.text[0], self.img.text[0] + self.img.text[1]
        seen = set()
        self.funcs = []
        for f in fdes:
            if t0 <= f.start < f.end <= tn and f.start not in seen:
                seen.add(f.start)
                self.funcs.append((f.start, f.end))
        self.funcs.sort()
        self.starts = [s for s, _ in self.funcs]
        self.text = (t0, tn)
        # MOD0's bss start / end are relative to the MOD0 record
        self.bss_end = self.img.mod0 + struct.unpack_from('<i', self.mem, self.img.mod0 + 12)[0]

    def word(self, off):
        return struct.unpack_from('<I', self.mem, off)[0]

    def words(self, s, e):
        return struct.unpack_from('<%dI' % ((e - s) // 4), self.mem, s)

    def func_at(self, off):
        i = bisect_right(self.starts, off) - 1
        if i >= 0 and self.funcs[i][0] <= off < self.funcs[i][1]:
            return i
        return None


def data_refs(words, start):
    """[(index of the user instruction, data address)] for ADRP + :lo12: pairs in a body (base register tracked per function)."""
    page = {}
    out = []
    for i, w in enumerate(words):
        pc = start + 4 * i
        if is_adrp(w):
            page[w & 31] = adrp_page(w, pc)
            continue
        u = lo12_user(w)
        if u and u[0] in page:
            rn, rd, imm, kind = u
            out.append((i, page[rn] + imm))
            if kind == 'add' and rd == rn:
                del page[rn]
            continue
        if (w & 0x1F000000) == 0x10000000 and not is_adrp(w):  # ADR
            imm = ((w >> 29) & 3) | (((w >> 5) & 0x7FFFF) << 2)
            out.append((i, pc + sext(imm, 21)))
        if is_bl(w) or is_b(w):
            page.clear()
    return out


def build(old_path, new_path):
    A, B = Module(old_path), Module(new_path)
    print('old %s: %d functions; new %s: %d functions' % (A.build_id, len(A.funcs), B.build_id, len(B.funcs)), flush=True)
    wa = [A.words(s, e) for s, e in A.funcs]
    wb = [B.words(s, e) for s, e in B.funcs]
    match = {}          # old func index -> (new func index, stage)
    rev = {}

    def pair(i, j, stage):
        if i in match or j in rev:
            return False
        match[i] = (j, stage)
        rev[j] = i
        return True

    def unique_pairs(keyf, stage):
        ka, kb = defaultdict(list), defaultdict(list)
        for i, w in enumerate(wa):
            if i not in match:
                ka[keyf(w)].append(i)
        for j, w in enumerate(wb):
            if j not in rev:
                kb[keyf(w)].append(j)
        n = 0
        for k, ia in ka.items():
            jb = kb.get(k)
            if len(ia) == 1 and jb and len(jb) == 1:
                n += pair(ia[0], jb[0], stage)
        return n

    print('exact', unique_pairs(lambda w: tuple(mask_exact(x) for x in w), 'exact'), flush=True)
    print('shape', unique_pairs(lambda w: tuple(skeleton(x) for x in w), 'shape'), flush=True)

    sk_a = [None] * len(wa)
    sk_b = [None] * len(wb)

    def ska(i):
        if sk_a[i] is None:
            sk_a[i] = [skeleton(x) for x in wa[i]]
        return sk_a[i]

    def skb(j):
        if sk_b[j] is None:
            sk_b[j] = [skeleton(x) for x in wb[j]]
        return sk_b[j]

    hists = {}

    def hist_of(sk):
        k = id(sk)
        h = hists.get(k)
        if h is None:
            h = hists[k] = Counter(sk)
        return h

    def aligned_words(i, j):
        """[(old word index, new word index)] of equal-skeleton instructions in a matched pair."""
        a, b = ska(i), skb(j)
        if a == b:
            return [(k, k) for k in range(len(a))]
        if len(a) * len(b) > 4e7:
            return []
        out = []
        for blk in difflib.SequenceMatcher(None, a, b, autojunk=False).get_matching_blocks():
            out.extend((blk.a + k, blk.b + k) for k in range(blk.size))
        return out

    # 3. calls, repeated until nothing new
    for rnd in range(6):
        n = 0
        for i, (j, _) in list(match.items()):
            sa, sb = A.funcs[i][0], B.funcs[j][0]
            for ka, kb in aligned_words(i, j):
                x, y = wa[i][ka], wb[j][kb]
                if (is_bl(x) and is_bl(y)) or (is_b(x) and is_b(y)):
                    ta, tb = branch_target(x, sa + 4 * ka), branch_target(y, sb + 4 * kb)
                    fi, fj = A.func_at(ta), B.func_at(tb)
                    if fi is not None and fj is not None and A.funcs[fi][0] == ta and B.funcs[fj][0] == tb:
                        n += pair(fi, fj, 'calls')
        print('calls round %d: %d' % (rnd, n), flush=True)
        if not n:
            break

    # 4. order: unmatched functions between matched neighbours
    def order_pass(threshold):
        n = 0
        anchors = sorted((i, j) for i, (j, _) in match.items())
        # the longest chain of anchors whose new indices increase (link order kept); a stray early match must not cut the rest out
        tails, tail_at, prev = [], [], [-1] * len(anchors)
        for k, (_, j) in enumerate(anchors):
            p = bisect_left(tails, j)
            if p == len(tails):
                tails.append(j)
                tail_at.append(k)
            else:
                tails[p] = j
                tail_at[p] = k
            prev[k] = tail_at[p - 1] if p else -1
        mono = []
        k = tail_at[-1] if tail_at else -1
        while k >= 0:
            mono.append(anchors[k])
            k = prev[k]
        mono.reverse()
        for (i0, j0), (i1, j1) in zip([(-1, -1)] + mono, mono + [(len(wa), len(wb))]):
            ga = [i for i in range(i0 + 1, i1) if i not in match]
            gb = [j for j in range(j0 + 1, j1) if j not in rev]
            if not ga or not gb:
                continue
            if len(ga) == len(gb) and len(ga) <= 3:
                for i, j in zip(ga, gb):
                    la, lb = len(wa[i]), len(wb[j])
                    if min(la, lb) / max(la, lb) >= 0.5:
                        n += pair(i, j, 'order')
                continue
            scored = []
            win = 12 + min(abs(len(ga) - len(gb)), 64)
            for p, i in enumerate(ga):
                q = p * len(gb) // len(ga)          # the same relative place in the new gap, +- win
                la = len(wa[i])
                hist_a = hist_of(ska(i))
                cands = []
                for j in gb[max(0, q - win):q + win + 1]:
                    lb = len(wb[j])
                    if min(la, lb) / max(la, lb) < 0.6 or la * lb > 4e6:
                        continue
                    # opcode-histogram overlap: an upper bound of the diff ratio, cheap
                    hb = hist_of(skb(j))
                    qr = 2 * sum((hist_a & hb).values()) / (la + lb)
                    if qr >= threshold:
                        cands.append((qr, j))
                for qr, j in sorted(cands, reverse=True)[:3]:
                    r = difflib.SequenceMatcher(None, ska(i), skb(j), autojunk=False).ratio()
                    if r >= threshold:
                        scored.append((r, i, j))
            for r, i, j in sorted(scored, reverse=True):
                n += pair(i, j, 'order')
        return n

    for rnd in range(6):
        n = order_pass(0.75 if rnd < 3 else 0.6)
        m = 0
        for i, (j, st) in list(match.items()):
            if st != 'order':
                continue
            sa, sb = A.funcs[i][0], B.funcs[j][0]
            for ka, kb in aligned_words(i, j):
                x, y = wa[i][ka], wb[j][kb]
                if is_bl(x) and is_bl(y):
                    fi, fj = A.func_at(branch_target(x, sa + 4 * ka)), B.func_at(branch_target(y, sb + 4 * kb))
                    if fi is not None and fj is not None:
                        m += pair(fi, fj, 'calls')
        print('order round %d: %d (+%d calls)' % (rnd, n, m), flush=True)
        if not n and not m:
            break

    # data: ADRP pairs of matched functions at aligned positions
    votes = defaultdict(Counter)
    for i, (j, st) in match.items():
        ra = dict(data_refs(wa[i], A.funcs[i][0]))
        rb = dict(data_refs(wb[j], B.funcs[j][0]))
        if not ra or not rb:
            continue
        for ka, kb in aligned_words(i, j):
            if ka in ra and kb in rb:
                votes[ra[ka]][rb[kb]] += 2 if st == 'exact' else 1
    dmap = {}
    for a, c in votes.items():
        (b, v), = c.most_common(1)
        if v * 2 > sum(c.values()) or v >= 3:
            dmap[a] = (b, v, sum(c.values()))
    print('data addresses named: %d' % len(dmap), flush=True)

    return {
        'old': {'build_id': A.build_id, 'funcs': A.funcs, 'text': A.text, 'bss_end': A.bss_end},
        'new': {'build_id': B.build_id, 'funcs': B.funcs, 'text': B.text, 'bss_end': B.bss_end},
        'match': match, 'data': dmap,
        'paths': (os.path.abspath(old_path), os.path.abspath(new_path)),
    }


class Map:
    def __init__(self, path, reverse=False):
        m = pickle.load(open(path, 'rb'))
        self.m = m
        self.rev = reverse
        o, n = (m['new'], m['old']) if reverse else (m['old'], m['new'])
        self.src, self.dst = o, n
        self.starts = [s for s, _ in o['funcs']]
        if reverse:
            self.fmatch = {j: (i, st) for i, (j, st) in m['match'].items()}
            self.dmap = {b: (a, v, t) for a, (b, v, t) in m['data'].items()}
        else:
            self.fmatch, self.dmap = m['match'], m['data']
        self.dkeys = sorted(self.dmap)
        self._mods = None

    def mods(self):
        if self._mods is None:
            pa, pb = self.m['paths']
            if self.rev:
                pa, pb = pb, pa
            self._mods = (Module(pa), Module(pb))
        return self._mods

    def func(self, off):
        i = bisect_right(self.starts, off) - 1
        if i >= 0 and self.src['funcs'][i][0] <= off < self.src['funcs'][i][1]:
            return i
        return None

    def lookup(self, off):
        """old main offset -> (new offset or None, how). how: exact/shape/calls/order[+aligned], data, data-near+0x.., unmatched."""
        t0, tn = self.src['text']
        if t0 <= off < tn:
            i = self.func(off)
            if i is None:
                return None, 'no-function'
            if i not in self.fmatch:
                return None, 'unmatched-function'
            j, st = self.fmatch[i]
            fa, fb = self.src['funcs'][i], self.dst['funcs'][j]
            if off == fa[0]:
                return fb[0], st
            A, B = self.mods()
            a = [skeleton(x) for x in A.words(*fa)]
            b = [skeleton(x) for x in B.words(*fb)]
            k = (off - fa[0]) // 4
            if a == b:
                return fb[0] + 4 * k, st + '+same'
            for blk in difflib.SequenceMatcher(None, a, b, autojunk=False).get_matching_blocks():
                if blk.a <= k < blk.a + blk.size:
                    return fb[0] + 4 * (blk.b + k - blk.a), st + '+aligned'
            return None, st + '+inserted-code'
        if off in self.dmap:
            b, v, t = self.dmap[off]
            return b, 'data(%d/%d)' % (v, t)
        i = bisect_right(self.dkeys, off) - 1
        if i >= 0:
            a = self.dkeys[i]
            b, v, t = self.dmap[a]
            return b + (off - a), 'data-near+0x%x' % (off - a)
        return None, 'unmapped'


def imm_values(words):
    """[(index, value)] of the offsets a body encodes: ADD/SUB immediates, LDR/STR unsigned and unscaled offsets, MOVZ/MOVK
    constants (the value once a register's MOVZ/MOVK run ends), and ADD #hi, LSL #12 followed by an ADD / LDR / STR off that register
    (the sum, at the low instruction)."""
    out = []
    hi = {}          # register -> high part from `add xd, xn, #hi, lsl 12`
    const = {}       # register -> MOVZ/MOVK value being built
    for i, w in enumerate(words):
        if (w & 0x7F800000) == 0x11000000 or (w & 0x7F800000) == 0x51000000:      # ADD / SUB (immediate)
            rn, rd, imm = (w >> 5) & 31, w & 31, (w >> 10) & 0xFFF
            if (w >> 22) & 1:
                imm <<= 12
                if (w & 0x7F800000) == 0x11000000:
                    hi[rd] = imm
                out.append((i, imm))
                continue
            if rn in hi and (w & 0x7F800000) == 0x11000000:
                out.append((i, hi[rn] + imm))
            out.append((i, imm))
            hi.pop(rd, None)
            continue
        u = lo12_user(w)
        if u and u[3] == 'mem':
            rn, rd, imm, _ = u
            if rn in hi:
                out.append((i, hi[rn] + imm))
            out.append((i, imm))
            continue
        if (w & 0x3B200C00) == 0x38000000:                                        # LDUR / STUR (unscaled, signed 9)
            out.append((i, sext((w >> 12) & 0x1FF, 9) & 0xFFFFFFFFFFFFFFFF))
            continue
        if (w & 0x7F800000) in (0x52800000, 0x72800000):                         # MOVZ / MOVK
            rd, hw, imm = w & 31, (w >> 21) & 3, (w >> 5) & 0xFFFF
            if (w & 0x7F800000) == 0x52800000:
                const[rd] = imm << (16 * hw)
            elif rd in const:
                const[rd] = (const[rd] & ~(0xFFFF << (16 * hw))) | (imm << (16 * hw))
            out.append((i, const.get(rd, 0)))
            continue
        if is_bl(w) or is_b(w):
            hi.clear()
            const.clear()
    return out


def field_votes(map_path, values, only=None, mods=None):
    """value -> Counter(new value) from every matched function pair that encodes the value at an aligned instruction (only: a set of
    old function indices to look in, else all)."""
    m = pickle.load(open(map_path, 'rb')) if isinstance(map_path, str) else map_path
    A, B = mods if mods else (Module(m['paths'][0]), Module(m['paths'][1]))
    want = set(values)
    votes = {v: Counter() for v in values}
    items = m['match'].items() if only is None else [(i, m['match'][i]) for i in only if i in m['match']]
    for i, (j, st) in items:
        fa, fb = m['old']['funcs'][i], m['new']['funcs'][j]
        wa = A.words(*fa)
        va = [(k, v) for k, v in imm_values(wa) if v in want]
        if not va:
            continue
        wb = B.words(*fb)
        a = [skeleton(x) for x in wa]
        b = [skeleton(x) for x in wb]
        if a == b:
            amap = {k: k for k in range(len(a))}
        else:
            if len(a) * len(b) > 4e7:
                continue
            amap = {}
            for blk in difflib.SequenceMatcher(None, a, b, autojunk=False).get_matching_blocks():
                for k in range(blk.size):
                    amap[blk.a + k] = blk.b + k
        vb = defaultdict(set)
        for k, v in imm_values(wb):
            vb[k].add(v)
        for k, v in va:
            kb = amap.get(k)
            if kb is None or not vb.get(kb):
                continue
            cands = vb[kb]
            # the same kind of value at the aligned instruction: prefer an equal one, else the one closest in size
            if v in cands:
                votes[v][v] += 1
            else:
                votes[v][min(cands, key=lambda c: abs(c - v))] += 1
    return votes


def convert_sites(map_path, src, dst, report):
    """main.sites (old addresses) -> the same file with new addresses. Comment lines are copied as they are. A site is converted when
    the map places it and the new instruction has the old one's skeleton (an entry hook: also a function start in the new build);
    otherwise its line is kept and marked `# VMAP-UNRESOLVED <how>` above it. Returns (converted, unresolved, pairs)."""
    import re
    mp = Map(map_path)
    A, B = mp.mods()
    starts_b = set(s for s, _ in mp.dst['funcs'])
    out, rep, pairs = [], [], []
    conv = bad = 0
    for line in open(src, encoding='utf-8'):
        m = re.match(r'^(\s*)(entryhook|midhook|inline)\s+(0x[0-9a-fA-F]+)(.*)$', line.rstrip('\n'))
        if not m:
            out.append(line.rstrip('\n'))
            continue
        ind, kind, a, rest = m.groups()
        v = int(a, 16)
        off = v - BASE
        new, how = mp.lookup(off)
        ok = new is not None
        why = how
        if ok and skeleton(A.word(off)) != skeleton(B.word(new)):
            ok, why = False, how + ' (instruction differs: %08x vs %08x)' % (A.word(off), B.word(new))
        if ok and kind == 'entryhook' and new not in starts_b:
            ok, why = False, how + ' (not a function start in the new build)'
        if ok:
            conv += 1
            pairs.append((new, off))
            out.append('%s%s 0x%x%s' % (ind, kind, new + BASE, rest))
        else:
            bad += 1
            rep.append('%s %s %s' % (kind, a, why))
            out.append('# VMAP-UNRESOLVED (old build address, not lifted until a person places it): %s' % why)
            out.append('# ' + line.rstrip('\n'))
    open(dst, 'w', encoding='utf-8', newline='\n').write('\n'.join(out) + '\n')
    open(report, 'w', encoding='utf-8').write('\n'.join(rep) + '\n')
    return conv, bad, pairs


def pointer_runs(mp):
    """For both builds: {offset: relative pointer target} of every RELATIVE relocation (vtables, tables of functions)."""
    A, B = mp.mods()
    if not hasattr(mp, '_ptrs'):
        mp._ptrs = tuple({o: a for o, info, a in M.img.relocs() if (info & 0xffffffff) == 0x403} for M in (A, B))
    return mp._ptrs


def locate_by_pointers(mp, off, before=4, after=12):
    """A data address in a run of relocated pointers (a vtable, a function table): the pointers around it are mapped through the
    function map and the same run is searched in the new build. Returns (new offset, votes, run length) or (None, 0, 0)."""
    pa, pb = pointer_runs(mp)
    old = []
    for k in range(-before, after):
        t = pa.get(off + 8 * k)
        if t is None:
            continue
        i = mp.func(t)
        if i is not None and mp.src['funcs'][i][0] == t and i in mp.fmatch:
            old.append((k, mp.dst['funcs'][mp.fmatch[i][0]][0]))
    if len(old) < 2:
        return None, 0, len(old)
    # candidate positions: every new slot holding the first mapped pointer, checked against the rest
    by_target = getattr(mp, '_by_target', None)
    if by_target is None:
        by_target = defaultdict(list)
        for o, t in pb.items():
            by_target[t].append(o)
        mp._by_target = by_target
    k0, t0 = old[0]
    best = (None, 0)
    for o in by_target.get(t0, []):
        base = o - 8 * k0
        hits = sum(1 for k, t in old if pb.get(base + 8 * k) == t)
        if hits > best[1]:
            best = (base, hits)
    return best[0], best[1], len(old)


def locate_slot(mp, off):
    """A pointer slot (a GOT entry, a table cell: a RELATIVE relocation in the old build) is placed by what it points at: the target
    is mapped, and the new build's slots that point at the mapped target are taken. Returns (new offset or None, why); the slot
    nearest the data map's guess wins when several point there (or None when no guess decides)."""
    A, B = mp.mods()
    ra = A.img.reloc_map()
    r = ra.get(off)
    if r is None or r[0] != 0x403:
        return None, 'not-a-slot'
    tgt = r[2]
    nt, how = mp.lookup(tgt)
    if nt is None:
        return None, 'slot target %x unplaced (%s)' % (tgt, how)
    if not hasattr(mp, '_slots_by_target'):
        d = defaultdict(list)
        for o, (t, _, a) in B.img.reloc_map().items():
            if t == 0x403:
                d[a].append(o)
        mp._slots_by_target = d
    cands = mp._slots_by_target.get(nt, [])
    if len(cands) == 1:
        return cands[0], 'slot(->%x %s)' % (tgt, how)
    guess, _ = mp.lookup(off)
    if cands and guess is not None:
        best = min(cands, key=lambda o: abs(o - guess))
        if abs(best - guess) < 0x1000:
            return best, 'slot(->%x %s, %d slots, nearest)' % (tgt, how, len(cands))
    return None, 'slot target %x has %d new slots' % (tgt, len(cands))


GOOD_CODE = ('exact', 'shape', 'calls', 'order')


def trusted(how, is_code_start):
    """Whether a lookup result may be written without a person checking it."""
    base = how.split('+')[0].split('(')[0]
    if base in GOOD_CODE:
        return is_code_start or how.endswith(('+same', '+aligned'))
    if base == 'data':
        v, t = how[how.index('(') + 1:-1].split('/')
        return int(v) >= 2 and int(v) * 3 >= int(t) * 2
    return False


def convert_sources(map_path, root, paths, report_out, manual_path=None, dry=False):
    """Every M(0x..) / A(0x..) literal in the game layer moves from the old build's value to the new one. The same literal elsewhere on
    that line (a log text, a comment) moves with it. A HookSite-style `{M(site), 0xWORD...` gets the new word when main's word differs
    there. A literal the map cannot place, or places without enough evidence, is left as it is and listed in the report."""
    import re
    mp = Map(map_path)
    A_, B_ = mp.mods()
    starts = set(s for s, _ in mp.src['funcs'])
    wrap = re.compile(r'\b(M|A)\((0x[0-9a-fA-F]+)\)')
    word_after = re.compile(r'\{\s*M\((0x[0-9a-fA-F]+)\)\s*,\s*(0x[0-9a-fA-F]{8})u?\b')
    pairs = {}          # new -> old (main offsets)
    report = []
    # placed by a person (RE): "old new  # why", one per line (--manual FILE); they win over the map
    manual = {}
    if manual_path:
        for ln in open(manual_path, encoding='utf-8'):
            ln = ln.split('#')[0].split()
            if len(ln) >= 2:
                manual[int(ln[0], 16)] = int(ln[1], 16)
    changed_files = 0
    for top in paths:
        for dp, _, fs in os.walk(os.path.join(root, top)):
            for fn in sorted(fs):
                if not fn.endswith(('.cpp', '.h', '.inc')):
                    continue
                p = os.path.join(dp, fn)
                rel = os.path.relpath(p, root).replace('\\', '/')
                raw = open(p, 'rb').read()
                text = raw.decode('utf-8')
                lines = text.split('\n')
                dirty = False
                for n, line in enumerate(lines):
                    if not wrap.search(line):
                        continue
                    moved = {}
                    # instruction words first, while the line still holds old sites
                    for m in word_after.finditer(line):
                        off, w = int(m.group(1), 16), int(m.group(2), 16)
                        new, how = (manual[off], 'manual') if off in manual else mp.lookup(off)
                        if new is None:
                            continue
                        if A_.word(off) != w:
                            report.append('%s:%d word %s at %s does not match the old main (%08x)' % (rel, n + 1, m.group(2), m.group(1), A_.word(off)))
                            continue
                        nw = B_.word(new)
                        if nw != w:
                            moved[('word', m.group(2))] = '0x%08xu' % nw

                    def sub(m):
                        kind, lit = m.group(1), m.group(2)
                        v = int(lit, 16)
                        off = v - BASE if kind == 'A' else v
                        new, how = mp.lookup(off)
                        in_text = mp.src['text'][0] <= off < mp.src['text'][1]
                        if off in manual:
                            new, how = manual[off], 'pointers(manual)'
                        elif not in_text:
                            sn, sw = locate_slot(mp, off)
                            if sn is not None:
                                if new is not None and new != sn:
                                    report.append('%s:%d %s(%s) slot %x overrides the data map (%x, %s)' % (rel, n + 1, kind, lit, sn, new, how))
                                new, how = sn, 'pointers(' + sw + ')'
                            elif sw != 'not-a-slot':
                                report.append('%s:%d %s(%s) is a pointer slot: %s' % (rel, n + 1, kind, lit, sw))
                                return m.group(0)
                        if not in_text and not how.startswith('pointers') and (new is None or not trusted(how, True)):
                            pn, hits, run = locate_by_pointers(mp, off)
                            if pn is not None and hits >= 3 and hits * 5 >= run * 4:
                                new, how = pn, 'pointers(%d/%d)' % (hits, run)
                        if new is None or not (how.startswith('pointers') or trusted(how, off in starts or not in_text)):
                            report.append('%s:%d %s(%s) not converted: %s' % (rel, n + 1, kind, lit, how))
                            return m.group(0)
                        if new in pairs and pairs[new] != off:
                            report.append('%s:%d %s(%s) CONFLICT: new %x already pairs with old %x' % (rel, n + 1, kind, lit, new, pairs[new]))
                            return m.group(0)
                        pairs[new] = off
                        nl = '0x%x' % (new + BASE if kind == 'A' else new)
                        moved[('lit', lit.lower())] = nl
                        return '%s(%s)' % (kind, nl)

                    out = wrap.sub(sub, line)
                    for (k, old), new in moved.items():
                        if k == 'word':
                            out = re.sub(r'(\{\s*M\(0x[0-9a-fA-F]+\)\s*,\s*)' + old + r'u?\b', lambda mm: mm.group(1) + new, out, count=1)
                    # the same old literal elsewhere on the line (log text, comment), as written
                    for (k, old), new in moved.items():
                        if k == 'lit':
                            out = re.sub(r'(?<![\w(])' + re.escape(old) + r'\b', new, out, flags=re.I)
                    if out != line:
                        lines[n] = out
                        dirty = True
                if dirty and not dry:
                    changed_files += 1
                    open(p, 'wb').write('\n'.join(lines).encode('utf-8'))
    open(report_out, 'w', encoding='utf-8').write('\n'.join(report) + '\n')
    return len(pairs), len(report), changed_files


LITERAL = None


def scan(map_path, root, paths):
    """Every hex literal of 5+ digits in the files under paths, with what it is in the old main: TSV rows
    file, line, literal, region (code-fn = a function start, code = inside one, data, bss, outside), wrapped (inside M( / A( ),
    the new value and how it maps."""
    import re
    global LITERAL
    LITERAL = re.compile(r'\b0x[0-9a-fA-F]{5,10}\b')
    mp = Map(map_path)
    o = mp.src
    starts = set(s for s, _ in o['funcs'])
    rows = []
    for top in paths:
        for dp, _, fs in os.walk(os.path.join(root, top)):
            for fn in sorted(fs):
                if not fn.endswith(('.cpp', '.h', '.inc', '.py', '.sites')):
                    continue
                p = os.path.join(dp, fn)
                rel = os.path.relpath(p, root).replace('\\', '/')
                for ln, line in enumerate(open(p, encoding='utf-8', errors='replace'), 1):
                    code = line.split('//')[0] if not fn.endswith(('.py', '.sites')) else line.split('#')[0]
                    for m in LITERAL.finditer(code):
                        v = int(m.group(0), 16)
                        off = v - BASE if v >= BASE else v
                        if off < o['text'][0] or off >= o['bss_end']:
                            region = 'outside'
                        elif off < o['text'][1]:
                            region = 'code-fn' if off in starts else 'code'
                        else:
                            region = 'data/bss'
                        pre = code[:m.start()].rstrip()
                        wrapped = pre.endswith(('M(', 'A('))
                        dst, how = mp.lookup(off) if region != 'outside' else (None, '')
                        new = '' if dst is None else (hex(dst + BASE) if v >= BASE else hex(dst))
                        rows.append((rel, ln, m.group(0), region, 'wrapped' if wrapped else '', new, how))
    return rows


def parse_addr(s):
    v = int(s, 16)
    return v - BASE if v >= BASE else v


def main(argv):
    cmd = argv[1]
    if cmd == 'build':
        res = build(argv[2], argv[3])
        pickle.dump(res, open(argv[4], 'wb'))
    elif cmd == 'stats':
        m = pickle.load(open(argv[2], 'rb'))
        c = Counter(st for _, st in m['match'].values())
        print('old', m['old']['build_id'], len(m['old']['funcs']), 'functions; new', m['new']['build_id'], len(m['new']['funcs']))
        print('matched', len(m['match']), dict(c), 'data', len(m['data']))
    elif cmd in ('convert', 'convert-dry'):
        # convert MAP.pickle ROOT REPORT.txt [--manual FILE] DIR...
        dirs = argv[5:]
        manual = dirs[1] if dirs[:1] == ['--manual'] else None
        n, bad, files = convert_sources(argv[2], argv[3], dirs[2:] if manual else dirs, argv[4], manual, dry=cmd == 'convert-dry')
        print('converted %d, report lines %d, files changed %d' % (n, bad, files))
    elif cmd == 'sites':
        # sites MAP.pickle OLD.sites NEW.sites REPORT.txt
        conv, bad, _ = convert_sites(argv[2], argv[3], argv[4], argv[5])
        print('converted %d, unresolved %d (report %s)' % (conv, bad, argv[5]))
    elif cmd == 'fieldfile':
        # fieldfile MAP.pickle FILE... : for each unwrapped hex literal >= 0x100 in code (not comments, not strings), the votes in the
        # functions the file names with M()/A() and their direct callees (local), next to the votes over all of main (global)
        import re
        mp = Map(argv[2])
        A_, B_ = mp.mods()
        strs = re.compile(r'"(?:\\.|[^"\\])*"')
        lit = re.compile(r'\b0x([0-9a-fA-F]{3,10})\b')
        wrap = re.compile(r'\b(M|A)\((0x[0-9a-fA-F]+)\)')
        for path in argv[3:]:
            text = open(path, encoding='utf-8').read()
            fns = set()
            for k, v in wrap.findall(text):
                off = int(v, 16) - (BASE if k == 'A' else 0)
                i = mp.func(off)
                if i is not None:
                    fns.add(i)
                    s, e = mp.src['funcs'][i]
                    for n, w in enumerate(A_.words(s, e)):
                        if is_bl(w):
                            c = mp.func(branch_target(w, s + 4 * n))
                            if c is not None:
                                fns.add(c)
            rows = []
            for n, line in enumerate(text.split('\n'), 1):
                code = strs.sub('""', line.split('//')[0])
                for mm in lit.finditer(code):
                    pre = code[:mm.start()].rstrip()
                    if pre.endswith(('M(', 'A(')):
                        continue
                    v = int(mm.group(1), 16)
                    if 0x100 <= v < 0x100000000:
                        rows.append((n, v))
            vals = sorted(set(v for _, v in rows))
            loc = field_votes(mp.m, vals, only=fns, mods=(A_, B_)) if vals else {}
            glob = field_votes(mp.m, vals, mods=(A_, B_)) if vals else {}

            def fmt(c):
                return ', '.join('%s x%d' % (hex(k), n) for k, n in c.most_common(3)) or '-'
            print('== %s (%d functions in context)' % (path, len(fns)))
            for n, v in rows:
                l, g = loc[v], glob[v]
                top = (l or g).most_common(1)
                verdict = 'no-evidence' if not top else ('same' if top[0][0] == v else 'CHANGED')
                print('%d\t%s\t%s\tlocal: %s\tglobal: %s' % (n, hex(v), verdict, fmt(l), fmt(g)))
    elif cmd == 'field':
        # field MAP.pickle VALUE... : how each struct offset reads in the new build (votes of aligned instructions)
        vals = [int(s, 16) for s in argv[3:]]
        for v, c in field_votes(argv[2], vals).items():
            tot = sum(c.values())
            top = ', '.join('%s x%d' % (hex(k), n) for k, n in c.most_common(3))
            verdict = 'no-evidence' if not tot else ('same' if c.most_common(1)[0][0] == v else 'CHANGED')
            print('%s\t%s\t%d\t%s' % (hex(v), verdict, tot, top))
    elif cmd == 'scan':
        # scan MAP.pickle ROOT DIR... > rows.tsv
        for r in scan(argv[2], argv[3], argv[4:]):
            print('\t'.join(str(x) for x in r))
    elif cmd in ('query', 'rquery'):
        mp = Map(argv[2], reverse=cmd == 'rquery')
        for s in argv[3:]:
            off = parse_addr(s)
            dst, how = mp.lookup(off)
            print('%s -> %s %s' % (s, hex(dst) if dst is not None else '-', how))
    else:
        print(__doc__)
        return 2
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv))
