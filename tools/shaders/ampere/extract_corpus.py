#!/usr/bin/env python3
"""Build the Ampere (NVN2) shader corpus of a KTGL game (title ID 0400A3A01EE4C000) from its RDB data and main.

Sources:
  * romfs motor_asset_re/<platform>/*.fdata and data/*.file: IDRK entries (see .weaver/ktgl_rdb.py); entries whose
    inflated data starts with '_S2G' (G2S shader container, type KTID 0x7bcd279f) or '_DOK' (system resources,
    type KTID 0x20a6a0bb) are searched for GLSLC outputs.
  * romfs LD_<x>.BIN through LI_<x>.IDX (the link data in the romfs root, chunked zlib entries): searched for GLSLC outputs as
    is (the title's, the menus' and the character pictures' shaders, which the RDB files do not have; #964).
  * main (decompressed ELF/NSO segment dump, or the ExeFS 'main' NSO itself, decompressed here): searched for GLSLC
    outputs as is.

A GLSLC output (NVN2 layout, see docs/AMPERE.md): u32 magic 0x19866891, +0x5c u32 output length, +0x64 u32 section count,
section header i at +0xa8 + 0x98*i = {u32 size, u32 offset from output, u32 type}; type 0 (GPU code) adds
+0x30 control offset, +0x34 code offset (both from the section data), +0x38 code length, +0x3c control length.

Output (--out). Blocks are named by the first 16 hex of SHA-1 of their bytes: the code area (SPH v4, then SASS), the control
sections, and the GLSLC output. manifest.tsv (one row per occurrence with all three hashes), unique.tsv (one row per distinct
code block, with its first occurrence's ctrl/glslc), summary.txt. The blocks themselves (--layout):
  * packs (default, what spirv_harness reads): per scanned file (task NN, in the order below) pack/<NN>.code, .ctrl, .glslc,
    each block appended once per file; unique.tsv adds code_ref, ctrl_ref, glslc_ref = "<NN>:<offset>:<length>". The glslc
    pack holds only what spirv_harness reads of a GLSLC output: its header and section table and the reflection section
    (reflection_part). A few large files instead of ~360,000 small ones: hours less on a hard drive.
  * files: code/<h>.bin, ctrl/<h>.bin, glslc/<h>.bin (whole GLSLC outputs), for the tools that read single blocks
    (ampere/oracle/sass_oracle.py, scripts/check_mufu_trig.py, ampere/decoder/tool: sassdecode).
Deterministic: files and entries are visited in sorted order; "first occurrence" is in that order.
Usage: python -I extract_corpus.py --romfs <romfs> [--romfs-base <base romfs>] [--main <main.elf>] --out <dir> [--jobs 4]
                                   [--layout packs|files]
  --romfs-base: the base game's romfs under an update's (the update's files win), for an update dumped without the base game's files
  --romfs and --romfs-base may name a .nup package (github.com/a55uka/nup SPEC.md format 1): its stored files are read in place, its
    compressed ones must be in the other layer, unpacked (pkp's [fs] romfs_base over a .nup, runtime/docs/CONFIG.md)
  --linkdata-only: the romfs root's link data alone (seconds instead of minutes): what a shader cache finished before the setup read it
    lacks (launcher shaders.rs add_linkdata, tools/android/shaders/build_shaders.py)
"""
import argparse, collections, hashlib, mmap, os, struct, sys, threading, zlib
from concurrent.futures import FIRST_COMPLETED, ProcessPoolExecutor, wait

IDRK = b'IDRK0000'
GLSLC_MAGIC = b'\x91\x68\x86\x19'
CTRL_MAGIC = 0x98761234
CTRL_STAGES = {0: 'vs', 1: 'ps', 2: 'gs', 3: 'tcs', 4: 'tes', 5: 'cs'}


def low_priority():
    if os.name == 'nt':
        import ctypes
        ctypes.windll.kernel32.SetPriorityClass(ctypes.windll.kernel32.GetCurrentProcess(), 0x4000)  # BELOW_NORMAL


def entries(d, lo, n):
    """The IDRK entries of the file at d[lo:n] (d: the mmap of the file, or of the .nup that holds it). Yields the entry offset in
    the file, then the absolute start and end of its data in d."""
    o = lo
    while o + 0x30 <= n:
        if d[o:o + 8] != IDRK:
            o = d.find(IDRK, o, n)
            if o < 0:
                return
        esz, csz, usz = struct.unpack_from('<QQQ', d, o + 8)
        _, fk, tk, fl = struct.unpack_from('<4I', d, o + 0x20)
        if esz < 0x30 or o + esz > n:
            return
        yield o - lo, o + esz - csz, o + esz, usz, fk, tk, fl
        o += esz


class Packed:
    """A file compressed in a .nup (one zstd frame per file): it cannot be read in place, a layer above must hold its unpacked copy."""
    def __init__(self, size):
        self.size = size


def nup_romfs(path):
    """A .nup's RomFS (the highest update's, else the base game's; add-ons are not programs): {path in the romfs: source}, a stored
    file as (package, offset, size), a compressed one as Packed(size). Every record is bounds checked: the package is the player's."""
    def bad(why):
        raise SystemExit(f'{path} cannot be read: {why}')
    real = os.path.getsize(path)
    with open(path, 'rb') as f:
        sb = f.read(0x80)
        if len(sb) < 0x80 or sb[:4] != b'NUP\x01':
            bad('not a .nup package')
        toc_off, toc_size = struct.unpack_from('<QQ', sb, 8)
        if struct.unpack_from('<I', sb, 0x4c)[0] != 0:
            bad('made with a newer .nup format')
        if toc_size < 0x30 or toc_size > 1 << 30 or toc_off > real or toc_size > real - toc_off:
            bad('its table of contents is out of bounds')
        f.seek(toc_off)
        t = f.read(toc_size)
    if t[:4] != b'TOC\x01':
        bad('its table of contents is invalid')
    pkgs, = struct.unpack_from('<I', t, 4)
    dirs, files, pool, pool_n = struct.unpack_from('<QQQQ', t, 8)
    dir_at = 0x30 + 0x40 * pkgs
    file_at = dir_at + 0x18 * dirs
    child_at = file_at + 0x50 * files
    if child_at > pool or (pool - child_at) % 4 or pool > len(t) or pool_n > len(t) - pool:
        bad('its table of contents is inconsistent')
    children = (pool - child_at) // 4

    def name(r):
        o, n = struct.unpack_from('<II', t, r)
        if n == 0 or o > pool_n or n > pool_n - o:
            bad('a name is out of bounds')
        v = t[pool + o:pool + o + n].decode('utf-8', 'replace')
        if v in ('.', '..') or any(c in v for c in '/\\:\0'):
            bad(f'a name cannot be used: {v!r}')
        return v

    best, rom = -1, None
    for i in range(pkgs):
        r = 0x30 + 0x40 * i
        d, ver = struct.unpack_from('<II', t, r + 0x10)
        rank = {0: 0, 1: 1 + ver}.get(t[r + 0x18], -1)
        if d != 0xFFFFFFFF and rank > best:
            best, rom = rank, d
    out = {}

    def walk(d, prefix, depth):
        if depth > 64 or d >= dirs:
            bad('its folder tree is invalid')
        first, count = struct.unpack_from('<II', t, dir_at + 0x18 * d + 8)
        if first > children or count > children - first:
            bad('its folder listing is out of bounds')
        for s in range(first, first + count):
            i, = struct.unpack_from('<I', t, child_at + 4 * s)
            if i < dirs:
                walk(i, prefix + name(dir_at + 0x18 * i) + '/', depth + 1)
                continue
            if i - dirs >= files:
                bad('it refers to a file that does not exist')
            r = file_at + 0x50 * (i - dirs)
            size, off, stored = struct.unpack_from('<QQQ', t, r + 8)
            packed = size > 0 and t[r + 0x40] != 0
            if size > 0 and ((not packed and stored != size) or off > real or stored > real - off):
                bad(f'{prefix}{name(r)} points outside the file')
            out[prefix + name(r)] = Packed(size) if packed else (path, off, size)
    if rom is not None:
        walk(rom, '', 0)
    return out


def layer(top):
    """One romfs layer, a folder or a .nup: ({path below motor_asset_re: source}, {name in the romfs root: source}). A folder is read
    as it always was (its motor_asset_re by that name, the root's files); a .nup's paths are compared without case, as a folder's are
    on the file systems that ignore it."""
    if os.path.isfile(top):
        files = nup_romfs(top)
        motor = {k.split('/', 1)[1]: v for k, v in files.items() if '/' in k and k.split('/', 1)[0].lower() == 'motor_asset_re'}
        return motor, {k: v for k, v in files.items() if '/' not in k}
    motor, root = {}, os.path.join(top, 'motor_asset_re')
    for r, _, fs in os.walk(root):
        for f in fs:
            p = os.path.join(r, f)
            motor[os.path.relpath(p, root).replace(os.sep, '/')] = p
    return motor, {f: os.path.join(top, f) for f in sorted(os.listdir(top)) if os.path.isfile(os.path.join(top, f))}


def over(upper, lower, what):
    """The source of a file served from [upper] (or [lower] when upper has none): a compressed .nup file needs an unpacked copy above
    it, of its size (pkp's [fs] romfs over a .nup as romfs_base checks the same)."""
    if upper is None:
        return lower
    if isinstance(lower, Packed) and not isinstance(upper, Packed) and src_size(upper) != lower.size:
        raise SystemExit(f'{what} is {src_size(upper)} bytes, but its copy in the .nup is {lower.size} bytes: unpack it again')
    return upper


def src_size(src):
    return src.size if isinstance(src, Packed) else src[2] if isinstance(src, tuple) else os.path.getsize(src)


class mapped:
    """with mapped(src) as (d, lo, hi): the file's bytes are d[lo:hi], d the mmap of the file or of the .nup holding it."""
    def __init__(self, src):
        self.src = src

    def __enter__(self):
        path = self.src[0] if isinstance(self.src, tuple) else self.src
        self.f = open(path, 'rb')
        self.d = mmap.mmap(self.f.fileno(), 0, access=mmap.ACCESS_READ)
        lo = self.src[1] if isinstance(self.src, tuple) else 0
        return self.d, lo, (lo + self.src[2]) if isinstance(self.src, tuple) else len(self.d)

    def __exit__(self, *_):
        self.d.close()
        self.f.close()


def inflate(d, a, b, flags, head=None):
    if not flags & 0x500000:
        return bytes(d[a:min(b, a + head) if head else b])
    new, lz4b = flags & 0x400000, (flags & 0x500000) == 0x500000
    out, got = [], 0
    while a + 4 <= b:
        if new:
            cs = struct.unpack_from('<H', d, a)[0]; a += 10
        else:
            cs = struct.unpack_from('<I', d, a)[0]; a += 4
        if not cs:
            break
        if lz4b:
            import lz4.block
            r = lz4.block.decompress(bytes(d[a:a + cs]), uncompressed_size=0x4000)
        else:
            r = zlib.decompress(bytes(d[a:a + cs]))
        out.append(r); got += len(r); a += cs
        if head and got >= head:
            break
    r = b''.join(out)
    return r[:head] if head else r


def stage_of(ctrl):
    """NVN stage from control +0x56 (u16): 0 vs, 1 ps, 2 gs, 3 tcs, 4 tes, 5 cs. Agrees with the SPH v4 shader type of
    every graphics block; one compute block's first instruction word happens to look like an SPH, so the SPH is not used."""
    return CTRL_STAGES.get(struct.unpack_from('<H', ctrl, 0x56)[0], '?') if len(ctrl) >= 0x58 else '?'


def glslc_outputs(d):
    """-> [(output offset, output bytes, [(section index, ctrl, code)])]"""
    res = []
    o = d.find(GLSLC_MAGIC)
    while o >= 0:
        ok = False
        if o + 0xa8 <= len(d):
            size, = struct.unpack_from('<I', d, o + 0x5c)
            nsec, = struct.unpack_from('<I', d, o + 0x64)
            if 0xa8 < size <= len(d) - o and 0 < nsec <= 16 and 0xa8 + 0x98 * nsec <= size:
                secs = []
                for i in range(nsec):
                    s = o + 0xa8 + 0x98 * i
                    ssz, soff, typ = struct.unpack_from('<3I', d, s)
                    if typ != 0:
                        continue
                    co, ko, kn, cn = struct.unpack_from('<4I', d, s + 0x30)
                    if soff + ssz > size or co + cn > ssz or ko + kn > ssz:
                        secs = None; break
                    base = o + soff
                    ctrl, code = bytes(d[base + co:base + co + cn]), bytes(d[base + ko:base + ko + kn])
                    if len(ctrl) < 8 or struct.unpack_from('<I', ctrl)[0] != CTRL_MAGIC:
                        secs = None; break
                    secs.append((i, ctrl, code))
                if secs:
                    res.append((o, bytes(d[o:o + size]), secs))
                    ok = True
                    o = d.find(GLSLC_MAGIC, o + size)
                    continue
        o = d.find(GLSLC_MAGIC, o + 4)
    return res


OUT = None
NO_REFS = ('', '', '')


def reflection_part(gb):
    """What spirv_harness reads of a GLSLC output (Nvn2Reflection.Read): the header and section table, then the first
    in-bounds reflection section (type 3), its offset rewritten to follow the table (its fields are relative to that offset).
    Without one, the header and table alone."""
    nsec, = struct.unpack_from('<I', gb, 0x64)
    head = 0xa8 + 0x98 * nsec
    for i in range(nsec):
        s = 0xa8 + 0x98 * i
        size, off, typ = struct.unpack_from('<3I', gb, s)
        if typ == 3 and off + size <= len(gb):
            out = bytearray(gb[:head])
            struct.pack_into('<I', out, s + 4, head)
            return bytes(out) + gb[off:off + size]
    return gb[:head]


class Packs:
    """One task's blocks, appended to pack/<NN>.code, .ctrl, .glslc. A code block is written once per task, with the ctrl and
    GLSLC output of its first occurrence in the task; every occurrence gets those refs. unique.tsv takes the refs of a block's
    first occurrence overall, which is always one that was written (the first in the first task that has the block)."""
    def __init__(self, out, nn):
        self.nn = nn
        self.f = {k: open(os.path.join(out, 'pack', f'{nn}.{k}'), 'wb') for k in ('code', 'ctrl', 'glslc')}
        self.refs = {}

    def _append(self, kind, data):
        f = self.f[kind]
        o = f.tell()
        f.write(data)
        return f'{self.nn}:{o}:{len(data)}'

    def add(self, h, ch, gh, code, ctrl, gb):
        r = self.refs.get(h)
        if r is None:
            r = self.refs[h] = (self._append('code', code), self._append('ctrl', ctrl), self._append('glslc', reflection_part(gb)))
        return r

    def close(self):
        for f in self.f.values():
            f.close()


class Files:
    """--layout files: each block as its own content-addressed file."""
    def add(self, h, ch, gh, code, ctrl, gb):
        put('code', h, code); put('ctrl', ch, ctrl); put('glslc', gh, gb)
        return NO_REFS

    def close(self):
        pass


def sink(out, nn, layout):
    return Packs(out, nn) if layout == 'packs' else Files()


def put(sub, h, data):
    """Content-addressed write (same name = same bytes, so parallel workers cannot disagree)."""
    p = os.path.join(OUT, sub, h + '.bin')
    if not os.path.exists(p):
        t = f'{p}.{os.getpid()}.tmp'
        with open(t, 'wb') as f:
            f.write(data)
        try:
            os.replace(t, p)
        except PermissionError:
            # Windows refuses to replace a file another worker (or a virus scanner) has open. That worker wrote the same
            # block (content-addressed), so keep its copy.
            if not os.path.exists(p):
                raise
            os.remove(t)


def slim(occs, out):
    """Write the blobs; return the rows without bytes (with the blocks' pack refs)."""
    rows = []
    for name, eo, fk, tk, tag, go, si, st, ctrl, code, gb in occs:
        h = hashlib.sha1(code).hexdigest()[:16]
        ch = hashlib.sha1(ctrl).hexdigest()[:16]
        gh = hashlib.sha1(gb).hexdigest()[:16]
        refs = out.add(h, ch, gh, code, ctrl, gb)
        rows.append((name, eo, fk, tk, tag, go, si, st, len(ctrl), len(code), h, ch, gh, refs))
    return rows


def scan_file(rel, src, out, nn, layout):
    global OUT
    OUT = out
    low_priority()
    rows = []
    name = rel.rsplit('/', 1)[-1]
    s = sink(out, nn, layout)
    try:
        with mapped(src) as (d, lo, hi):
            for o, a, b, usz, fk, tk, fl in entries(d, lo, hi):
                tag = inflate(d, a, b, fl, 8)
                if tag[:4] not in (b'_S2G', b'_DOK'):
                    continue
                data = inflate(d, a, b, fl)
                rows += slim([(name, o, fk, tk, tag.decode('latin1'), go, si, stage_of(ctrl), ctrl, code, gb)
                              for go, gb, secs in glslc_outputs(data) for si, ctrl, code in secs], s)
    finally:
        s.close()
    return rows


def nso_image(d):
    """A compressed NSO (the ExeFS 'main' as dumped) -> its memory image: .text, .rodata, .data at their memory offsets
    (header +0x10 three {file off, mem off, size, align}, +0x60 compressed sizes, flag bits 0..2 = segment LZ4-compressed)."""
    flags, = struct.unpack_from('<I', d, 0xc)
    segs = [struct.unpack_from('<4I', d, 0x10 + 0x10 * i) for i in range(3)]
    csz = struct.unpack_from('<3I', d, 0x60)
    img = bytearray(max(m + s for _, m, s, _ in segs))
    for i, (fo, mo, sz, _) in enumerate(segs):
        if flags & (1 << i):
            import lz4.block
            seg = lz4.block.decompress(bytes(d[fo:fo + csz[i]]), uncompressed_size=sz)
        else:
            seg = bytes(d[fo:fo + sz])
        img[mo:mo + len(seg)] = seg
    return bytes(img)


def linkdata(idx, d):
    """The romfs root's link data (LI_<x>.IDX + LD_<x>.BIN), the game's other archive next to the RDB files: the index is u64
    {offset, size, stored size, compressed} per entry; a compressed entry is u32 chunk size, u32 chunk count, u32 size, u32 stored
    size per chunk, then from the next 0x80 boundary each chunk as u32 length + zlib stream (stored as is when it would not
    shrink), every chunk 0x80-aligned. Yields (entry offset, data)."""
    def up(x):
        return (x + 0x7f) & ~0x7f
    for i in range(len(idx) // 32):
        o, size, _, packed = struct.unpack_from('<4Q', idx, i * 32)
        if not size:
            continue
        if not packed:
            yield o, bytes(d[o:o + size])
            continue
        try:
            csize, n, total = struct.unpack_from('<3I', d, o)
            p, out = up(o + 12 + 4 * n), []
            for k in range(n):
                ln, = struct.unpack_from('<I', d, p)
                c = bytes(d[p + 4:p + 4 + ln])
                if len(c) != ln:
                    raise struct.error('chunk cut off by the end of the file')
                # a chunk shorter than its own size is a zlib stream; one stored as is has its full size (its first byte can be 0x78)
                out.append(zlib.decompress(c) if ln < min(csize, total - k * csize) else c)
                p = up(p + 4 + ln)
        except (struct.error, zlib.error):
            continue   # a damaged or unknown entry costs only its own blocks, not the setup
        yield o, b''.join(out)


def check_linkdata():
    """Self-check (--self-check): a zlib chunk, a stored chunk starting with 0x78, and two damaged entries that are skipped (past the
    end, cut off by the end)."""
    def entry(chunks, csize):
        raw = b''.join(chunks)
        head = struct.pack('<3I', csize, len(chunks), len(raw))
        body = bytearray()
        for c in chunks:
            z = zlib.compress(c)
            s = z if len(z) < len(c) else c
            body += struct.pack('<I', len(s)) + s
            body += b'\0' * (-len(body) % 0x80)
        stored = head + b''.join(struct.pack('<I', 0) for _ in chunks)
        return stored + b'\0' * (-len(stored) % 0x80) + bytes(body), raw
    a, ra = entry([b'A' * 256, b'x' * 100], 256)              # compressible: two zlib streams
    b, rb = entry([b'\x78' + os.urandom(63)], 64)             # incompressible, stored as is, starts like a zlib header
    d = a + b'\0' * (-len(a) % 0x80)
    ob = len(d)
    d += b
    idx = struct.pack('<4Q', 0, len(ra), len(a), 1) + struct.pack('<4Q', ob, len(rb), len(b), 1) + \
        struct.pack('<4Q', len(d) + 4096, 64, 64, 1)          # past the end: skipped
    c, rc = entry([os.urandom(64)], 64)                        # stored, then cut off by the end of the file: skipped
    oc = len(d) + (-len(d) % 0x80)
    d += b'\0' * (oc - len(d)) + c[:0x80 + 4 + 30]          # header block, length word, 30 of its 64 bytes
    idx += struct.pack('<4Q', oc, len(rc), len(c), 1)
    got = list(linkdata(idx, d))
    assert got == [(0, ra), (ob, rb)], got
    print('linkdata self-check: ok')


def scan_linkdata(name, src, out, nn, layout):
    """LD_<x>.BIN through its LI_<x>.IDX: the GLSLC outputs in its entries (the shaders the game builds its title, menus and
    character pictures from: 479 blocks for 2.0.1, 239 of them in no RDB file, #964). src: (LD source, LI source)."""
    global OUT
    OUT = out
    low_priority()
    with mapped(src[1]) as (d, lo, hi):
        idx = bytes(d[lo:hi])
    s = sink(out, nn, layout)
    try:
        with mapped(src[0]) as (m, lo, hi):
            with memoryview(m)[lo:hi] as d:
                return slim([(name, eo, 0, 0, 'link', go, si, stage_of(ctrl), ctrl, code, gb)
                             for eo, data in linkdata(idx, d) for go, gb, secs in glslc_outputs(data) for si, ctrl, code in secs], s)
    finally:
        s.close()


def scan_main(_, path, out, nn, layout):
    global OUT
    OUT = out
    low_priority()
    d = open(path, 'rb').read()
    if d[:4] == b'NSO0':
        d = nso_image(d)
    s = sink(out, nn, layout)
    try:
        return slim([(os.path.basename(path), 0, 0, 0, 'main', go, si, stage_of(ctrl), ctrl, code, gb)
                     for go, gb, secs in glslc_outputs(d) for si, ctrl, code in secs], s)
    finally:
        s.close()


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--romfs', required=True)
    ap.add_argument('--romfs-base', help="the base game's romfs, layered under --romfs (files of --romfs win)")
    ap.add_argument('--main')
    ap.add_argument('--out', required=True)
    ap.add_argument('--jobs', type=int, default=4)
    ap.add_argument('--layout', choices=('packs', 'files'), default='packs', help='how the blocks are written (see above)')
    ap.add_argument('--linkdata-only', action='store_true', help="scan only the romfs root's link data (LD_<x>.BIN)")
    ap.add_argument('--progress', action='store_true', help='print "done: <file>", "scan: <done> <total>" and, while a file takes long, "running: <file> ..." lines')
    a = ap.parse_args()
    # the romfs as served, layer by layer: the update's (--romfs) files win over the base game's
    layers = [layer(top) for top in [a.romfs] + ([a.romfs_base] if a.romfs_base else [])]
    by_rel, rooted = {}, {}
    for motor, root in layers:
        for k, v in motor.items():
            if k.endswith(('.fdata', '.file')):
                by_rel[k] = over(by_rel.get(k), v, 'motor_asset_re/' + k)
        for k, v in root.items():
            rooted[k] = over(rooted.get(k), v, k)
    # (name for the progress lines, source, function): the results are read in this order (it decides the outputs), but the
    # largest files are submitted first, so the scan doesn't end on a 2.4 GB file started late
    # the romfs root's link data, LD_<x>.BIN with its LI_<x>.IDX (last, so the pack numbers of the files above stay as they were):
    # the first layer that has the pair; with a .nup the pair may be split between the layers (its LI compressed, its LD stored)
    nup = any(os.path.isfile(top) for top in [a.romfs, a.romfs_base] if top)
    links = {}
    for _, root in layers:
        for k in sorted(root):
            li = 'LI' + k[2:-4] + '.IDX'
            if k.startswith('LD_') and k.endswith('.BIN') and k not in links and (li in root or (nup and li in rooted)):
                links[k] = (rooted[k] if nup else root[k], rooted[li] if nup else root[li])
    packed = sorted(['motor_asset_re/' + k for k, v in by_rel.items() if isinstance(v, Packed)] +
                    [k for k, pair in links.items() if any(isinstance(x, Packed) for x in pair)])
    if packed:
        raise SystemExit(f'{packed[0]}{f" and {len(packed) - 1} more files are" if len(packed) > 1 else " is"} compressed in the .nup and '
                         'no unpacked copy is in the layer above it (--romfs over the .nup as --romfs-base): unpack them first')
    tasks = [] if a.linkdata_only else [(k, by_rel[k], scan_file) for k in sorted(by_rel)] + ([('main', a.main, scan_main)] if a.main else [])
    tasks += [(k, links[k], scan_linkdata) for k in sorted(links)]
    for sub in ('pack',) if a.layout == 'packs' else ('code', 'ctrl', 'glslc'):
        os.makedirs(os.path.join(a.out, sub), exist_ok=True)
    seen = {}
    ctrl_variants = collections.defaultdict(set)
    occ = collections.Counter()
    rows = []
    with ProcessPoolExecutor(a.jobs) as ex:
        futs = [None] * len(tasks)
        for i in sorted(range(len(tasks)), key=lambda i: -src_size(tasks[i][1][0] if tasks[i][2] is scan_linkdata else tasks[i][1])):
            futs[i] = ex.submit(tasks[i][2], tasks[i][0], tasks[i][1], a.out, i, a.layout)
        # Progress comes from this process only: on Windows the workers' stdout doesn't reach the launcher's pipe.
        # Per finished file "done: <file>" (or "failed: <file>") and "scan: <done> <total>" (the launcher's setup reads it);
        # after a minute without one, "running: <file> ..." names the files being scanned (plus at most one queued next).
        # Callbacks run in the executor's thread, or here when the file had already finished: the lock keeps the count and
        # the line pairs together.
        if a.progress:
            done, lock = [0], threading.Lock()
            def tick(fut, name):
                with lock:
                    done[0] += 1
                    print(f"{'failed' if fut.exception() else 'done'}: {name}", flush=True)
                    print(f'scan: {done[0]} {len(futs)}', flush=True)
            for f, (name, _, _) in zip(futs, tasks):
                f.add_done_callback(lambda fut, n=name: tick(fut, n))
        pending = set(futs)
        while pending:
            finished, pending = wait(pending, timeout=60, return_when=FIRST_COMPLETED)
            if not finished and a.progress:
                with lock:
                    print('running: ' + ' '.join(n for f, (n, _, _) in zip(futs, tasks) if f.running()), flush=True)
        results = [f.result() for f in futs]
    for res in results:
        for name, eo, fk, tk, tag, go, si, st, cn, kn, h, ch, gh, refs in res:
            occ[h] += 1
            ctrl_variants[h].add(ch)
            if h not in seen:
                seen[h] = (st, kn, cn, name, eo, go, ch, gh, refs)
            rows.append(f'{name}\t{eo:#x}\t{fk:08x}\t{tk:08x}\t{tag}\t{go:#x}\t{si}\t{st}\t{cn:#x}\t{kn:#x}\t{h}\t{ch}\t{gh}')
    with open(os.path.join(a.out, 'manifest.tsv'), 'w', newline='\n') as f:
        f.write('source\tentry_off\tfile_ktid\ttype_ktid\tcontainer\tglslc_off\tsection\tstage\tctrl_size\tcode_size'
                '\tcode_sha1_16\tctrl_sha1_16\tglslc_sha1_16\n')
        f.write('\n'.join(rows) + '\n')
    with open(os.path.join(a.out, 'unique.tsv'), 'w', newline='\n') as f:
        f.write('code_sha1_16\tstage\tcode_size\tctrl_size\toccurrences\tctrl_variants\tfirst_source\tentry_off\tglslc_off'
                '\tfirst_ctrl\tfirst_glslc' + ('\tcode_ref\tctrl_ref\tglslc_ref' if a.layout == 'packs' else '') + '\n')
        for h in sorted(seen):
            st, kn, cn, name, eo, go, ch, gh, refs = seen[h]
            tail = ''.join('\t' + r for r in refs) if a.layout == 'packs' else ''
            f.write(f'{h}\t{st}\t{kn:#x}\t{cn:#x}\t{occ[h]}\t{len(ctrl_variants[h])}\t{name}\t{eo:#x}\t{go:#x}\t{ch}\t{gh}{tail}\n')
    by_all = collections.Counter(r.split('\t')[7] for r in rows)   # manifest rows: no refs
    by_uni = collections.Counter(v[0] for v in seen.values())
    s = [f'occurrences {len(rows)}  unique code blocks {len(seen)}']
    for st in sorted(set(by_all) | set(by_uni)):
        s.append(f'  {st}: {by_all[st]} occurrences, {by_uni[st]} unique')
    s.append('ctrl sizes (unique code): ' + ', '.join(f'{k:#x}:{v}' for k, v in
                                                     sorted(collections.Counter(v[2] for v in seen.values()).items())))
    open(os.path.join(a.out, 'summary.txt'), 'w', newline='\n').write('\n'.join(s) + '\n')
    print('\n'.join(s))


if __name__ == '__main__':
    check_linkdata() if sys.argv[1:] == ['--self-check'] else main()
