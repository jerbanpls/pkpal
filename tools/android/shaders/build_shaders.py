#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""On-device shader setup: builds <data>/shader_cache from the dump on the phone, as the PC launcher's Set up does (launcher/app/src/build/
shaders.rs + archive.rs), with the same output: spirv.archive/NNNNNN.pack segments (NXSPACK1, one zstd frame per shader),
spirv/results.tsv and setup.json. The runtime writes spirv.preload.pack itself on the first start.

  1. extract: tools/shaders/ampere/extract_corpus.py finds every shader block in romfs and exefs/main -> shader_cache/corpus
  2. translate: libspirv_harness.so (NativeAOT build of tools/shaders/harness, --host desktop: the PC's output, byte for byte) in chunks;
     each chunk is packed into a new archive segment and its rows appended to results.tsv as soon as it is done, so a stopped run
     resumes where it was (a block with a results row is never translated again)
  3. the corpus is deleted, setup.json marks the cache complete
A run on a finished cache translates only what it lacks: the blocks the game dumped while it ran (translate_dumped), and once, for a
cache finished before the setup read the romfs root's link data, that data's blocks (add_linkdata). The app starts one after a game
session that dumped some, and when the cache has no linkdata.done.

Progress on stdout, one event per line: @@STEP i/n name, @@PROGRESS done/total unit, @@LOG text, @@DONE path, @@ERROR text.
usage: python -I -u build_shaders.py --data /sdcard/PKPal --native-lib-dir <dir> --extractor <extract_corpus.py> [--jobs 6] [--chunk 2000]
"""
import argparse, json, os, shutil, signal, struct, subprocess, sys, threading, time

TRANSLATOR_REV = 2          # launcher/app/src/build/shaders.rs TRANSLATOR_REV: the cache a PC setup of this revision writes
ZSTD_LEVEL = 6              # archive.rs LEVEL
# a chunk's translator that writes no progress line for STALL_S and uses under STALL_CPU_S of CPU time in that window has hung (seen
# once on a Tensor G2: asleep since its start with two clock ticks of CPU, for 4 hours, until the app was closed). A slow translator
# always burns CPU, however slow the phone, so it is never ended for that; a hung one is ended and its chunk runs once more.
STALL_S = 600
STALL_CPU_S = 1.0
MAGIC, VERSION, HEADER, ENTRY = b"NXSPACK1", 1, 32, 40


def say(kind, text):
    print(f"@@{kind} {text}", flush=True)


def fail(text):
    say("ERROR", text)
    sys.exit(1)


def read_tsv(path):
    with open(path, encoding="utf-8") as f:
        lines = f.read().splitlines()
    return (lines[0], lines[1:]) if lines else ("", [])


def write_segment(arch_dir, items):
    """items: [(hash, spirv bytes)] -> the next NNNNNN.pack, written to .tmp, synced, renamed (shader_archive.rs write_segment)."""
    from compression import zstd
    os.makedirs(arch_dir, exist_ok=True)
    nums = [int(n[:6]) for n in os.listdir(arch_dir) if len(n) == 11 and n.endswith(".pack") and n[:6].isdigit()]
    fin = os.path.join(arch_dir, "%06d.pack" % (max(nums, default=0) + 1))
    tmp = fin + ".tmp"
    index, off = bytearray(), HEADER
    with open(tmp, "wb") as f:
        f.write(b"\0" * HEADER)
        for h, raw in items:
            frame = zstd.compress(raw, ZSTD_LEVEL)
            f.write(frame)
            index += struct.pack("<16sQQII", h.encode()[:16], 0, off, len(frame), len(raw))
            off += len(frame)
        f.write(index)
        f.seek(0)
        f.write(struct.pack("<8sIIQQ", MAGIC, VERSION, len(items), off, 0))
        f.flush()
        os.fsync(f.fileno())
    os.replace(tmp, fin)


def free_gib(path):
    st = os.statvfs(path)
    return st.f_bavail * st.f_frsize / (1 << 30)


# The tool that runs right now (extractor or translator). A stop (SIGTERM from the app's Pause) ends it too: otherwise the translator
# kept running on its own after the driver exited, a phone full of busy cores for a job nobody waits for.
CHILD = None


def on_term(signum, frame):
    if CHILD is not None and CHILD.poll() is None:
        CHILD.terminate()
        try:
            CHILD.wait(timeout=10)
        except subprocess.TimeoutExpired:
            CHILD.kill()
    sys.exit(2)


def run_tool(cmd, watch=None):
    """subprocess.run with the child remembered for on_term; watch(child), when given, runs beside it on its own thread until both end."""
    global CHILD
    CHILD = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    t = threading.Thread(target=watch, args=(CHILD,), daemon=True) if watch else None
    if t:
        t.start()
    out = CHILD.communicate()[0]
    if t:
        t.join()
    rc, CHILD = CHILD.returncode, None
    return subprocess.CompletedProcess(cmd, rc, out)


def cpu_seconds(pid):
    """CPU time (user + system, every thread) of pid and its descendants, in seconds; 0 when it is gone."""
    tree = {}
    for d in os.listdir("/proc"):
        if d.isdigit():
            try:
                with open(f"/proc/{d}/stat") as f:
                    st = f.read().rsplit(")", 1)[1].split()
                tree.setdefault(int(st[1]), []).append((int(d), int(st[11]) + int(st[12])))   # ppid; utime + stime
            except (OSError, IndexError, ValueError):
                pass
    own = {c: t for kids in tree.values() for c, t in kids}
    total, todo = own.get(pid, 0), [pid]
    while todo:
        for c, t in tree.get(todo.pop(), []):
            total += t
            todo.append(c)
    return total / os.sysconf("SC_CLK_TCK")


def watch_translator(proc, progress, on_line, stall_s=None):
    """While `proc` runs: passes each new last progress line of the file `progress` to on_line, and ends `proc` when it has written
    none for stall_s (STALL_S) and used under STALL_CPU_S of CPU time meanwhile. True when it ended it."""
    stall_s = STALL_S if stall_s is None else stall_s
    tick = min(2.0, stall_s / 4)
    seen, quiet, cpu0, then = None, 0.0, cpu_seconds(proc.pid), time.monotonic()
    while proc.poll() is None:
        time.sleep(tick)
        # only time this watcher was awake counts: when Android freezes the app (this script and the translator are in its cgroup) or
        # the CPU sleeps, the gap is one long step, counted as one tick, so a thawed translator is never taken for a hung one
        now = time.monotonic()
        quiet, then = quiet + min(now - then, 2 * tick), now
        try:
            with open(progress, encoding="utf-8") as f:
                text = f.read()
        except OSError:
            text = ""
        if text != seen:
            seen, quiet, cpu0 = text, 0.0, cpu_seconds(proc.pid)
            last = [l for l in text.splitlines() if "/" in l and l.split()[-1].count("/") == 1]
            try:
                if last:
                    on_line(last[-1])
            except ValueError:   # a line it cannot read must not end the watch
                pass
        elif quiet > stall_s:
            cpu = cpu_seconds(proc.pid)
            if cpu - cpu0 < STALL_CPU_S and proc.poll() is None:   # (a gone child's CPU time reads 0)
                proc.kill()
                return True
            quiet, cpu0 = 0.0, cpu   # slow but working: a new window
    return False


def commit_stage(stage, arch, results):
    """A harness run's .spv files in `stage` -> the next archive segment, then its rows appended to results.tsv."""
    sheader, srows = read_tsv(os.path.join(stage, "results.tsv"))
    srows = [r for r in srows if r.count("\t") == sheader.count("\t")]   # a stopped run's half-written last row is no translation
    items = []
    for r in srows:
        h = r.split("\t", 1)[0]
        f = os.path.join(stage, h + ".spv")
        if os.path.exists(f):
            with open(f, "rb") as s:
                items.append((h, s.read()))
    if items:
        write_segment(arch, items)
    # rows after their shaders are in the archive: a stop between the two translates the chunk again, never loses a shader
    new = not os.path.exists(results)
    with open(results, "a", encoding="utf-8") as f:
        if new:
            f.write(sheader + "\n")
        f.write("".join(r + "\n" for r in srows))
        f.flush()
        os.fsync(f.fileno())
    return len(srows)


def translate_dumped(missing, arch, results, stage, harness, jobs):
    """The blocks the game used that the cache has no translation for: the runtime writes each to [nvn] dump_missing
    (nvn_shaders.cpp dump_missing_block: code_<h>.bin, ctrl_<h>.bin, manifest.tsv). A cache made before the setup read the game's link
    data lacks about 200 of them for 2.0.1 (the title's pictures, menus, the player character: black, #964). The PC launcher translates
    that folder before a start (shaders.rs translate_missing); this does the same for the phone. The folder is removed afterwards, also
    when a block failed: its results row keeps it out of the next run here, though the game dumps it again when it next uses it."""
    manifest = os.path.join(missing, "manifest.tsv")
    if not os.path.exists(manifest):
        return
    header, rows = read_tsv(manifest)
    done = set()
    if os.path.exists(results):
        with open(results, encoding="utf-8") as f:
            done = {l.split("\t", 1)[0] for l in f}
    todo, seen = [], set()
    for r in rows:
        f = r.split("\t")
        if len(f) > 12 and f[10] not in done and f[10] not in seen:   # 10 hash, 11 code file, 12 control file
            seen.add(f[10])
            todo.append(r)
    if todo:
        say("STEP", "1/1 translate")
        say("LOG", f"{len(todo)} shader blocks the game used that the cache did not have")
        # only the blocks still to do: the harness reads every manifest.tsv under the folder it is given, paths relative to it
        work = missing + ".todo"
        shutil.rmtree(work, ignore_errors=True)
        os.makedirs(work)
        with open(os.path.join(work, "manifest.tsv"), "w", encoding="utf-8") as f:
            f.write(header + "\n")
            for r in todo:
                f.write("\t".join(os.path.join(missing, v) if k in (11, 12) else v for k, v in enumerate(r.split("\t"))) + "\n")
        shutil.rmtree(stage, ignore_errors=True)
        p = run_tool([harness, "--batch", work, "--out", stage, "--jobs", str(jobs), "--host", "desktop", "--no-val"])
        if p.returncode != 0:
            fail(f"the shader translator failed (exit {p.returncode}): {p.stdout.strip().splitlines()[-1] if p.stdout.strip() else ''}")
        n = commit_stage(stage, arch, results)
        say("PROGRESS", f"{n}/{len(todo)} shaders")
        shutil.rmtree(stage, ignore_errors=True)
        shutil.rmtree(work, ignore_errors=True)
    shutil.rmtree(missing, ignore_errors=True)


def add_linkdata(cache, extractor, romfs, romfs_base, arch, results, stage, harness, jobs):
    """A finished cache without linkdata.done: the blocks of the romfs root's link data it has no row for (extract_corpus.py
    --linkdata-only, about 250 MB read), translated into a new segment plus rows, as launcher shaders.rs add_linkdata does on the
    PC. A cache finished before the setup read the link data lacks up to 239 of them for 2.0.1 (27 once the game added the 212 the
    title and the island draw with). Nothing else changes: setup.json, the other rows and segments stay as they are."""
    stamp = os.path.join(cache, "linkdata.done")
    if os.path.exists(stamp) or not os.path.isdir(romfs):
        return
    corpus = os.path.join(cache, "linkdata")
    shutil.rmtree(corpus, ignore_errors=True)
    say("STEP", "1/2 extract")
    p = run_tool([sys.executable, "-I", "-B", extractor, "--romfs", romfs, "--out", corpus, "--jobs", "1", "--linkdata-only"]
                 + (["--romfs-base", romfs_base] if romfs_base else []))
    if p.returncode != 0:
        fail(f"the shader extractor failed (exit {p.returncode}): {p.stdout.strip().splitlines()[-1] if p.stdout.strip() else ''}")
    header, rows = read_tsv(os.path.join(corpus, "unique.tsv"))
    with open(results, encoding="utf-8") as f:
        done = {l.split("\t", 1)[0] for l in f}
    todo = [r for r in rows if r.split("\t", 1)[0] not in done]
    say("LOG", f"link data: {len(rows)} shader blocks, {len(todo)} of them not in the cache yet")
    if todo:
        say("STEP", "2/2 translate")
        with open(os.path.join(corpus, "unique.tsv"), "w", encoding="utf-8") as f:
            f.write(header + "\n" + "\n".join(todo) + "\n")
        shutil.rmtree(stage, ignore_errors=True)
        p = run_tool([harness, "--batch", corpus, "--out", stage, "--jobs", str(jobs), "--host", "desktop", "--no-val"])
        if p.returncode != 0:
            fail(f"the shader translator failed (exit {p.returncode}): {p.stdout.strip().splitlines()[-1] if p.stdout.strip() else ''}")
        say("PROGRESS", f"{commit_stage(stage, arch, results)}/{len(todo)} shaders")
        shutil.rmtree(stage, ignore_errors=True)
    shutil.rmtree(corpus, ignore_errors=True)
    open(stamp, "w").close()


def main():
    signal.signal(signal.SIGTERM, on_term)
    ap = argparse.ArgumentParser()
    ap.add_argument("--data", required=True, help="data root: dump/romfs, dump/exefs/main, shader_cache/")
    ap.add_argument("--native-lib-dir", required=True)
    ap.add_argument("--extractor", required=True, help="extract_corpus.py")
    ap.add_argument("--jobs", type=int, default=6)
    ap.add_argument("--chunk", type=int, default=2000)
    # a dump the app reads in place (pkp.ini [fs]) instead of <data>/dump
    ap.add_argument("--romfs", help="the romfs folder (default <data>/dump/romfs)")
    ap.add_argument("--romfs-base", help="the base game's romfs, layered under --romfs (an update dumped without the base's files)")
    ap.add_argument("--main", help="exefs/main, or the exefs folder holding it (default <data>/dump/exefs/main)")
    ap.add_argument("--min-free-gib", type=float, default=12.0,
                    help="free space demanded at the start (default 12, the full game's peak; lower only for a test on a partial romfs)")
    a = ap.parse_args()

    data = os.path.abspath(a.data)
    romfs = os.path.abspath(a.romfs) if a.romfs else os.path.join(data, "dump", "romfs")
    main_nso = os.path.abspath(a.main) if a.main else os.path.join(data, "dump", "exefs", "main")
    if os.path.isdir(main_nso):
        main_nso = os.path.join(main_nso, "main")
    romfs_base = os.path.abspath(a.romfs_base) if a.romfs_base else None
    cache = os.path.join(data, "shader_cache")
    corpus, spirv = os.path.join(cache, "corpus"), os.path.join(cache, "spirv")
    # a chunk's loose SPIR-V (about 500 MB in 2000 files) in app storage (TMPDIR, BuildService), not on shared storage: every file
    # written there goes through the FUSE daemon (MediaProvider), which kept the translator waiting with cores idle; only the packed
    # segment is written to the cache
    stage = os.path.join(os.environ.get("TMPDIR") or cache, "shader_stage")
    arch, results = os.path.join(cache, "spirv.archive"), os.path.join(cache, "spirv", "results.tsv")
    harness = os.path.join(a.native_lib_dir, "libspirv_harness.so")
    all_tsv = os.path.join(corpus, "unique_all.tsv")
    try:
        with open(os.path.join(cache, "setup.json"), encoding="utf-8") as f:
            m = json.load(f)
    except (OSError, ValueError):
        m = {}
    if m.get("complete") and m.get("translator", 0) >= TRANSLATOR_REV and os.path.exists(results):
        # a finished cache (made here or imported from a PC): only the blocks the game dumped while it ran are left, and the link
        # data's for a cache finished before the setup read it. Outside the try above: an error here fails this short job, it never
        # falls through into a full setup over a finished cache
        translate_dumped(os.path.join(cache, "missing"), arch, results, stage, harness, a.jobs)
        add_linkdata(cache, a.extractor, romfs, romfs_base, arch, results, stage, harness, a.jobs)
        say("DONE", cache)
        return
    for p, what in ((romfs, "romfs"), (main_nso, "exefs/main"), (harness, "translator"), (a.extractor, "extractor"),
                    *(((romfs_base, "base romfs"),) if romfs_base else ())):
        if not os.path.exists(p):
            fail(f"missing {what}: {p}")
    try:
        import compression.zstd  # noqa: F401  (Python 3.14 stdlib; the archive needs it)
    except ImportError:
        fail("this Python has no compression.zstd")
    os.makedirs(spirv, exist_ok=True)
    # the peak: corpus (4.8 GB for 2.0.1) + archive (6.2 GB) + one chunk of loose SPIR-V; checked again before each chunk
    if not os.path.exists(all_tsv) and free_gib(cache) < a.min_free_gib:
        fail(f"{free_gib(cache):.1f} GiB free on the data storage; the shader setup needs {a.min_free_gib:g} GiB at its peak (6.6 GiB when done)")

    # 1. extract
    say("STEP", "1/3 extract")
    if not os.path.exists(all_tsv):
        cmd = [sys.executable, "-I", "-B", a.extractor, "--romfs", romfs, "--main", main_nso, "--out", corpus,
               "--jobs", str(min(a.jobs, 2)), "--progress"] + (["--romfs-base", romfs_base] if romfs_base else [])   # 2.5 GB resident at 4 jobs on the PC; the phone has about 3 GB free
        global CHILD
        p = CHILD = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        for line in p.stdout:
            line = line.rstrip()
            if line.startswith("scan: "):
                d, t = line[6:].split()[:2]
                say("PROGRESS", f"{d}/{t} files")
            elif line:
                say("LOG", line)
        rc, CHILD = p.wait(), None
        if rc != 0:
            fail(f"the shader extractor failed (exit {rc})")
        os.replace(os.path.join(corpus, "unique.tsv"), all_tsv)

    # 2. translate what results.tsv does not list yet
    say("STEP", "2/3 translate")
    uheader, urows = read_tsv(all_tsv)
    done = set()
    rheader = ""
    if os.path.exists(results):
        rheader, rrows = read_tsv(results)
        done = {r.split("\t", 1)[0] for r in rrows}
    todo = [r for r in urows if r.split("\t", 1)[0] not in done]
    total, finished = len(urows), len(urows) - len(todo)
    say("LOG", f"{total} shader blocks, {finished} already translated")
    for k in range(0, len(todo), a.chunk):
        if free_gib(cache) < 1.0:
            fail(f"only {free_gib(cache):.1f} GiB free on the data storage; free some space and start again (the work so far is kept)")
        part = todo[k:k + a.chunk]
        shutil.rmtree(stage, ignore_errors=True)
        with open(os.path.join(corpus, "unique.tsv"), "w", encoding="utf-8") as f:
            f.write(uheader + "\n" + "\n".join(part) + "\n")
        cmd = [harness, "--batch", corpus, "--out", stage, "--jobs", str(a.jobs), "--host", "desktop", "--no-val"]
        for attempt in (1, 2):
            hung = []
            # the harness writes "<t> s  <done>/<total>" lines to harness_progress.txt (every 500 blocks)
            p = run_tool(cmd, lambda proc, base=finished: hung.append(watch_translator(proc, os.path.join(stage, "harness_progress.txt"),
                lambda l: say("PROGRESS", f"{base + int(l.split()[-1].split('/')[0])}/{total} shaders"))))
            if not (any(hung) and attempt == 1):
                break
            # what it translated before it hung is kept: committed, and the rest of the chunk runs again
            say("LOG", f"the shader translator stopped working ({STALL_S // 60} minutes without progress or CPU time): starting it again")
            if os.path.exists(os.path.join(stage, "results.tsv")):
                finished += commit_stage(stage, arch, results)
                with open(results, encoding="utf-8") as f:
                    have = {l.split("\t", 1)[0] for l in f}
                part = [r for r in part if r.split("\t", 1)[0] not in have]
                with open(os.path.join(corpus, "unique.tsv"), "w", encoding="utf-8") as f:
                    f.write(uheader + "\n" + "\n".join(part) + "\n")
            shutil.rmtree(stage, ignore_errors=True)
            if not part:   # it hung after its last row: nothing is left to run again
                p = None
                break
        if p is not None:
            if p.returncode != 0:
                fail(f"the shader translator failed (exit {p.returncode}): {p.stdout.strip().splitlines()[-1] if p.stdout.strip() else ''}")
            commit_stage(stage, arch, results)
        finished += len(part)
        say("PROGRESS", f"{finished}/{total} shaders")
    shutil.rmtree(stage, ignore_errors=True)

    # 3. finish: the marker the launcher and runtime read (shaders.rs Marker), corpus removed
    say("STEP", "3/3 finish")
    with open(os.path.join(cache, "setup.json"), "w", encoding="utf-8") as f:
        json.dump({"romfs": romfs, "extracted": True, "blocks": total, "complete": True, "translator": TRANSLATOR_REV,
                   "storage": "compact"}, f, indent=2)
    # a corpus with the link data's blocks (unique.tsv column 6, the first source) needs no add_linkdata; one extracted before (a setup
    # paused across the app update) gets it at the next run on the finished cache
    if any(r.split("\t")[6].startswith("LD_") for r in urows if r.count("\t") >= 6):
        open(os.path.join(cache, "linkdata.done"), "w").close()
    shutil.rmtree(corpus, ignore_errors=True)
    say("DONE", cache)


if __name__ == "__main__":
    main()
