# SPDX-License-Identifier: GPL-3.0-or-later
"""First-run game build of release model (b): turns the player's own dump into pkp.exe on their PC.

    python -I tools/build/pkp_build.py --exefs <dump>/updates/<v>/exefs --game <install folder> [--jobs N] [--keep]
    python -I tools/build/pkp_build.py --check [--next] --game <install folder>
    python -I tools/build/pkp_build.py --prepare --exefs <dump>/updates/<v>/exefs --game <install folder> [--jobs N]
    python -I tools/build/pkp_build.py --adopt | --revert --game <install folder>
    build, --prepare and --check also take the player's options: --optimize [--save-dir <save>] [--profdata <llvm-profdata>],
    --tune-cpu (use_options(); the optimized build's profile: pgo/pkp_pgo.py)

The package ships no game code. This script
  1. verifies the dump's ExeFS against dump_hashes.json (the supported build: sha256 of every module + main's build ID),
  2. lifts the four NSOs with the bundled lifter (recomp/nxrecomp) into <game>/build/lift,
  3. compiles the generated C++ with the bundled Zig (zig c++, mingw target) into <game>/build/obj, in parallel,
  4. archives the objects into one library per module in <game>/build/lib (kept after the build),
  5. links pkp.exe = sdk/pkp_stub.cpp + the module libraries + sdk/pkp_rt.lib (the runtime, pkp_rt.dll in the package),
  6. deletes the generated sources and objects (unless --keep) and records the result in <game>/build/done.json.

Stamps, one per stage. The library stamp (lib_stamp(): the dump's main build ID and module hashes, the lifter sources,
the site lists, the module table, the locals mode, the compile flags and the compiler) is everything the module libraries are
made from. lib/stamp.json holds it for the finished libraries.
A release that changes none of it (only the runtime or the SDK files) links again from the kept libraries: steps 2-4 are
skipped. Any other change, a missing or unreadable stamp, or a stamp from an older release (another FORMAT or shape)
lifts, compiles and links again (the old pkp.exe stays until the new one is linked over it).
Per module: module_stamp() is what one module's lift, objects and library are made from (its NSO and its site list, besides the
lifter, flags and compiler). lib/modules.json keeps it with the libraries and state.json with the lift and obj folders, so a changed
library stamp lifts and compiles only the modules whose own stamp changed (a new site in main's list leaves sdk, subsdk0 and
rtld alone); the others keep their library.
done.json is the full stamp (the dump plus tool_stamp(): everything in this package that goes into pkp.exe). --check
compares it with this package's tools only (no dump check, about a second) and prints one JSON line
{"current": bool, "reason": text, "relink": bool}; exit 0 current, 4 not but the kept libraries match (Set up only links), 3 not.
--check --next asks the same about build/next/ (below).

Updates (class Layout): the launcher runs the downloaded release's copy of this script with --prepare before it puts that
release in place. The build then goes to <game>/build/next/ (pkp.exe, lib/, done.json, its lift and obj folders,
and on Linux and macOS the files link() puts beside the executable, listed in OUTPUTS), so the installed build stays as it is
and playable meanwhile. Its lib/ starts as hard links of the installed libraries (seed_lib()), so unchanged modules are not
built again and a runtime-only release only links; build/objcache, the lock and the cancel file are shared, so a stopped
prepare continues where it stopped. After the swap, --adopt moves build/next/ into place by renames (seconds), the replaced
build to build/prev/ (for --revert, until the launcher's update has finished); a journal (ADOPTING) lets any later run finish
an adoption a power cut stopped, so a half-adopted folder never stays. A normal Set up adopts a finished build/next/ that
matches its tools instead of building again.

Object cache: every compiled object is also kept in <game>/build/objcache under a key of its source text, the generated headers
less the declarations it never names, the lifter's headers as the compiler sees them (class IncludeView: preprocessed, so a
comment or another platform's branch is no change), the compiler and the flags (class ObjCache), so Set up again
after a release that changes only some translation units compiles only those (a new hook site rewrites a few of main's units
and adds a declaration to funcs.h, which the other units do not name). It survives the stamp reset and the cleanup after
linking, is trimmed to --cache-mb (default 3072, 0 = off) and never serves a partial or damaged entry.
The key formula is the players' cache: KEY_SCHEME says what a change to it costs.

Resumable: a module's lift counts once its marker file is written, an object once it is renamed into place, so a stopped
build continues where it stopped. A file named <game>/build/cancel stops it (the launcher's Pause).
Power cuts: every file a later run trusts without reading it again (a lifted module's sources, an object, a cache entry, a
library, pkp.exe) is flushed to the disk before the step that makes it trusted (flush()); otherwise a power cut can keep the
rename and the size but not the data, and an object read as zeros past that point failed the link on every Set up again.
Zig's own cache lasts one run, and an object whose end reads as zeros (an older release's, or a disk that dropped the flush)
is compiled again (whole_object()).
Targets: the host's by default (above). --target android-arm64 builds the Android game library instead: libpkpgame.so (the
SDK's stub with SDL_main + the module libraries, linked against libpkp_rt.so) in place of the executable, with clang++ and llvm-ar
from --ndk (default $ANDROID_NDK_HOME) or given one by one (--cxx, --ar, --sysroot), so the same script can run where there is no
NDK layout (use_target()). The flags and the compiler are in the stamps and the cache keys, so the targets' objects never mix.
A PC stays usable meanwhile: pkp_guard.py lowers the jobs to what the free memory holds, waits when there is none, and ends a tool and
runs it again when other programs need the memory.
Output for the launcher, one per line on stdout:  @progress <phase> <done> <total> <text>  /  @error <text>  /  @paused memory and
@resumed memory (it waits for free memory)  /  @short memory|drive (before the @error of a build that gave up for want of it)
Exit codes: 0 done, 1 error, 2 cancelled.
"""
import argparse
import contextlib
import hashlib
import json
import os
import platform
import re
import shutil
import struct
import subprocess
import sys
import threading
import time
from concurrent.futures import ThreadPoolExecutor, FIRST_COMPLETED, wait

# The launcher reads this script's stdout and stderr as UTF-8, and lift() reads its --lift-one children's the same way. Under -I
# Python writes a pipe in the ANSI code page (cp1252 on a Portuguese Windows), so an @error naming a folder such as
# "OneDrive\Área de Trabalho" reached the launcher as bytes it could not read, and Set up failed with no reason (#630).
for _stream in (sys.stdout, sys.stderr):
    if hasattr(_stream, 'reconfigure'):
        _stream.reconfigure(encoding='utf-8', errors='replace')
HERE = os.path.dirname(os.path.abspath(__file__))
RECOMP = os.path.join(HERE, 'recomp')
SDK = os.path.join(HERE, 'sdk')
DARWIN = sys.platform == 'darwin'
LINUX = sys.platform.startswith('linux')
# Windows: the bundled Zig. Linux (the native launcher): a Linux build of the same Zig version, which it fetches into
# tools/linux/zig (PKP_ZIG overrides it); it cross-compiles the same x86_64-windows-gnu objects
ZIG = (os.path.join(HERE, 'zig', 'zig.exe') if os.name == 'nt'
       else os.environ.get('PKP_ZIG') or os.path.join(os.path.dirname(HERE), 'linux', 'zig', 'zig'))
FORMAT = 3          # bump when the build layout or the stamp changes: older builds (partial or done) are then started over
# macOS: pkp's own program identity, the CFBundleIdentifier an Info.plist linked into the executable gives it (write_identity).
# Metal keeps compiled shaders in a cache per identity, and a binary without one shares its folder with every other program
# outside an app bundle. IDENTITY is in the build stamp: a change links pkp again.
APP_ID = 'org.pkp-recomp.game'
IDENTITY = 1
# the lifter as game-build/scripts/make-release.ps1 ships it: paths under RECOMP, the same in the zip (tools/build/recomp/...)
# and in the repo (recomp/...)
LIFTER = ['nxrecomp', 'include/nxrecomp', 'games/pkp/CMakeLists.txt', 'games/pkp/config.py']
# Files of LIFTER that were removed without a change to what the lifter writes, with their last sha256: tree_hash() counts them as if
# they were there, so the removal alone builds no player's game again. Clear it with the next change to the lifter, which does anyway.
REMOVED = {}
# Files of LIFTER rewritten without a change to what the lifter writes (checked over every module of the game), as path: (sha256 of
# that rewrite, sha256 it is counted as): the rewrite alone builds no player's game again. Any later edit has another sha256 and counts
# as itself. Clear it with the next change to the lifter that does change the output.
SAME_OUTPUT = {}
# what the link takes from sdk/ besides the lifted objects and the runtime library (stamped on its own, as 'runtime')
if DARWIN:
    SDK_FILES = ['pkp_stub.cpp', 'pkp_rt_api.h', 'guest_segment.py']
elif LINUX:
    # Linux needs no resource script (pkp.rc/pkp.manifest are Windows) and no guest segment (the runtime reserves the range
    # itself with MAP_FIXED_NOREPLACE).
    SDK_FILES = ['pkp_stub.cpp', 'pkp_rt_api.h']
else:
    SDK_FILES = ['pkp_stub.cpp', 'pkp_rt_api.h', 'pkp.rc', 'pkp.manifest']

# the module table and the compile flags come from the bundled lifter, the same tables the developer build (CMake) reads:
# recomp/games/pkp/config.py (modules) and recomp/nxrecomp/compile_flags.py (ZIG_MINGW)
sys.path.insert(0, RECOMP)
from nxrecomp import compile_flags, modheader   # noqa: E402
from nxrecomp.config import load_game, reg_locals_mode   # noqa: E402
GAME = load_game('pkp')
# A kit whose runtime is built for another guest base than the canonical one has sdk/guest_base.txt (written by the runtime build,
# runtime/cmake/guest_layout.cmake): the module table and the site lists are then moved there (guest_layout.py, next to this script).
# Without the file nothing here changes: guest_layout.py is not even loaded.
GUEST_SLIDE = 0
if os.path.isfile(os.path.join(SDK, 'guest_base.txt')):
    import importlib.util
    _spec = importlib.util.spec_from_file_location('guest_layout', os.path.join(HERE, 'guest_layout.py'))
    guest_layout = importlib.util.module_from_spec(_spec)
    _spec.loader.exec_module(guest_layout)
    GUEST_SLIDE = guest_layout.slide(GAME, guest_layout.read_base(os.path.join(SDK, 'guest_base.txt')))
    GAME = guest_layout.placed(GAME, GUEST_SLIDE)
# name, NSO file, guest base, NxModule.index, translation units
MODULES = [(m.name, m.source, m.base, i, m.shards) for i, m in enumerate(GAME.modules)]
# site lists per module, as paths under RECOMP (main's main.sites)
SITES = {m.name: 'games/pkp/' + m.sites for m in GAME.modules if m.sites}
if DARWIN:   # Cloud Islands: elsewhere the runtime redirects that function while the game runs, which Apple silicon refuses. Named here
    # and not in config.py, which is part of LIFTER: there it would translate every player's game again
    SITES['sdk'] = 'games/pkp/sdk.sites'
if DARWIN:
    # macOS: Apple clang from the Command Line Tools (the package needs them, and the launcher says so when they are missing),
    # and the runtime as a dylib. The exe is Mach-O, so the guest segment is injected after the link.
    # Through xcrun: the Command Line Tools' clang++ invoked by its own path has no SDK sysroot, so the C++20 headers
    # (<bit>, <span>) are not found. xcrun supplies -isysroot.
    CLANGXX = ['xcrun', 'clang++']
    AR = shutil.which('ar') or 'ar'
    RUNTIME_LIB = 'libpkp_rt.dylib'
    TARGET_ARCH = 'arm64' if platform.machine() in ('arm64', 'aarch64') else platform.machine()
    CXXFLAGS = compile_flags.for_arch(TARGET_ARCH, 'clang') + ['-std=c++20']
    COMPILER = CLANGXX
elif LINUX:
    # Linux: the same bundled Zig, targeting x86_64-linux-gnu or aarch64-linux-gnu, and the runtime as a
    # shared object the exe finds next to itself (-rpath $ORIGIN). No guest segment: the runtime reserves the guest ranges.
    RUNTIME_LIB = 'libpkp_rt.so'
    IS_AARCH64 = platform.machine().lower() in ('aarch64', 'arm64')
    CXXFLAGS = compile_flags.ZIG_LINUX_ARM64 if IS_AARCH64 else compile_flags.ZIG_LINUX
    COMPILER = [ZIG, 'c++']
else:
    RUNTIME_LIB = 'pkp_rt.lib'
    CXXFLAGS = compile_flags.ZIG_MINGW
    COMPILER = [ZIG, 'c++']             # the compile command before the flags (tests put a fake one here)
MODULE_STAMPS = 'modules.json'          # in lib/: {module: module_stamp()} of the kept libraries
# in <game>/build/: a prepared build (--prepare) and the build --adopt replaced (until the launcher's update ends; --revert)
NEXT, PREV = 'next', 'prev'
ADOPTING = 'adopting.json'              # in <game>/build/: the moves of an adoption under way; every run finishes it first
ADOPTED = 'adopted.json'                # in build/prev/: the moves of the last adoption, which --revert undoes
OUTPUTS = 'outputs.json'                # in build/next/: what link() wrote beside the executable, for --adopt
# guest registers and flags in C locals (recomp/nxrecomp/locals.py): the game config's reg_locals; PKP_LOCALS=off|exact|aapcs
# overrides it for a test build. In the stamps, so another mode lifts and compiles again
try:
    LOCALS = reg_locals_mode(GAME, os.environ.get('PKP_LOCALS'))
except ValueError as e:
    sys.exit('PKP_LOCALS: %s' % e)
# What the tools take, for the guard (pkp_guard.py): (always, with each shard of the module or byte of the source). Measured with 3.0.0
# on Linux with Python 3.13 and Zig's clang, as the most that all processes of a tool had together.
# The lifter (#1190): main (230 shards) 1.9 GiB with one job and 3.9 with 4, sdk (45) 0.85 with 2, the two small modules under 0.2.
LIFT_MEM_KEPT = (100 << 20, 5 << 20)
LIFT_MEM_PER_JOB = (240 << 20, 2 << 20)
# A compile: 0.3 to 0.42 GiB for the units of 3 to 4 MB, 2.1 for main's module_main.cpp (36 MB).
COMPILE_MEM = (240 << 20, 54)
LINK_MEM = 1024 << 20                   # archiving a module or linking, one at a time
SHORT_TRIES = 5                         # a tool that fails while memory is short runs this often before the failure counts
CACHE_MB = 3072                         # default size cap of <game>/build/objcache
# The object cache's key formula (ObjCache.key, IncludeView). Every player's cache is keyed with it: a change to what goes into
# a key, or to how it is hashed, compiles all of the game again on every PC, once (0.11.1 did, for sources that had not changed
# by one byte). Change the formula only together with something that compiles everything anyway (a flag or compiler change),
# and raise this number then, so the old entries are plainly another scheme's.
KEY_SCHEME = 2
# ObjCache: the lifter headers a unit includes, '#include <nxrecomp/cxx.h>' (the generated ones are quoted: _header_view)
INCLUDE_RE = re.compile(r'^[ \t]*#[ \t]*include[ \t]*<([^>\n]+)>', re.M)
EXE = 'pkp' if (DARWIN or LINUX) else 'pkp.exe'    # the game executable the build links and --check looks for
ARCHIVER = [ZIG, 'ar']                  # archive(), except on macOS (Apple's ar)
TARGET = None                           # None: the host's own build; else a --target (use_target())
TARGETS = ('android-arm64',)
# The player's build options (use_options(), the launcher's and the app's "Optimized build" and "Tune for this CPU"). {} is the normal
# build: nothing below changes it, so its flags, stamps and cache keys stay exactly as they were.
OPTIONS = {}
LINK_EXTRA = []                         # use_options(): what the link adds (the test version's profile runtime, the hot-function order)
# The start program and the lifted code use nothing of the C++ library; zig would build it first, about half of what a small PC waits
# for at the link. Only the test version's profile_writer.cpp needs it (use_options()).
ZIG_LINK = ['-nostdlib++']
BASE_CXXFLAGS = None                    # use_options(): the flags before any option
STAMP_FORM = {}                         # use_options(): a flag naming a file of the player's -> its form in stamps and cache keys
PGO_DIR = os.path.join(HERE, 'pgo')     # the optimized build's files (pgo/pkp_pgo.py); pgo/tools: llvm-profdata, the profile runtime
WRITER_DEFINE = '-DPKP_PROFILE_FILE=%s'  # where pgo/profile_writer.cpp saves the test version's counts (a C string)


def use_target(target, ndk=None, cxx=None, ar=None, sysroot=None):
    """Re-binds the platform globals above for a --target (only main() calls it, before anything reads them). android-arm64:
    libpkpgame.so for SDL to dlopen, linked against libpkp_rt.so, with clang++ and llvm-ar (an NDK's, or cxx/ar given directly);
    the SDK gives the Android entry (pkp_stub_android.cpp, SDL_main) and the export list besides pkp_stub.cpp. sysroot goes on the
    compile command, so it is part of the compiler in the stamps.
    The flags are the Linux AArch64 table's (compile_flags.ZIG_LINUX_ARM64) with clang's own Android triple in place of Zig's
    -target (Zig has no bionic; API 30 is the app's minimum, keep the two equal) and -fPIC (the objects go into a shared library).
    They are built here rather than added to compile_flags.py, so the lifter files every player's build stamp hashes stay as they are."""
    global TARGET, COMPILER, CXXFLAGS, ARCHIVER, RUNTIME_LIB, EXE, SDK_FILES
    if target not in TARGETS:
        raise Fail('Unknown target %s (known: %s)' % (target, ', '.join(TARGETS)))
    if ndk and not (cxx and ar):
        import glob
        bins = sorted(glob.glob(os.path.join(ndk, 'toolchains', 'llvm', 'prebuilt', '*', 'bin')))
        if not bins:
            raise Fail('%s is not an Android NDK (no toolchains/llvm/prebuilt/*/bin)' % ndk)
        exe = '.exe' if os.name == 'nt' else ''
        cxx = cxx or os.path.join(bins[0], 'clang++' + exe)
        ar = ar or os.path.join(bins[0], 'llvm-ar' + exe)
    if not (cxx and ar):
        raise Fail('--target %s needs --ndk (or $ANDROID_NDK_HOME), or --cxx and --ar' % target)
    flags = list(compile_flags.ZIG_LINUX_ARM64)
    i = flags.index('-target')
    flags[i:i + 2] = ['--target=aarch64-linux-android30']
    TARGET = target
    COMPILER = [cxx] + (['--sysroot=' + sysroot] if sysroot else [])
    # recomp/native (outside every desktop stamp): the forced include and the post-lift rewrite of the Android build (native FP and
    # NEON through the host's own instructions, FCMP conditions from the operands). ARMv8.2 LSE atomics inline: every phone that runs
    # the game has them.
    CXXFLAGS = flags + ['-fPIC', '-march=armv8.2-a', '-mno-outline-atomics', '-include', os.path.join(RECOMP, 'native', 'nx_native.h')]
    ARCHIVER = [ar]
    RUNTIME_LIB = 'libpkp_rt.so'
    EXE = 'libpkpgame.so'
    SDK_FILES = ['pkp_stub.cpp', 'pkp_stub_android.cpp', 'pkpgame_android.ver', 'pkp_rt_api.h']


def load_pgo():
    """pgo/pkp_pgo.py, loaded only for an optimized build (the normal build never reads it)."""
    import importlib.util
    spec = importlib.util.spec_from_file_location('pkp_pgo', os.path.join(PGO_DIR, 'pkp_pgo.py'))
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def native_cpu(flags):
    """What -mcpu=native resolves to here (`-###`: the last "-target-cpu" and a hash of the "-target-feature" list, Zig and clang
    alike). The build compiles with -mcpu=native, so it gets this CPU's real features (a model name would not: a Skylake-family
    Pentium without AVX is "skylake"); stamps and cache keys hold this, so a copy on another processor is out of date (--check)."""
    base = [f for f in flags if not f.startswith(('-march=', '-mcpu='))]
    r = subprocess.run(COMPILER + base + ['-mcpu=native', '-###', '-x', 'c++', '-c', os.devnull, '-o', os.devnull],
                       capture_output=True, text=True, stdin=subprocess.DEVNULL)
    text = r.stderr + r.stdout
    cpus = re.findall(r'"-target-cpu" "([^"]+)"', text)
    if not cpus:
        raise Fail('Tune for this CPU: the compiler could not name this processor.')
    features = re.findall(r'"-target-feature" "([^"]+)"', text)
    return '%s:%s' % (cpus[-1], hashlib.sha256(' '.join(sorted(features)).encode()).hexdigest()[:12]), set(features)


# The bundled clang 22.1.8 crashes in the x86 back end on sdk/c_015.cpp (and -O1 too; not -O0) when these four features come
# together: Intel AVX-512 client parts such as Rocket Lake, Ice Lake and Tiger Lake under Tune for this CPU (#1097, reproduced
# with the player's own -cc1 line). Without IFMA it compiles; the lifted code has no use for vpmadd52.
IFMA_CRASH_FEATURES = {'+avx512ifma', '+avx512vl', '+prefer-256-bit', '+slow-pmullq'}


def profile_tools(profdata=None):
    """(llvm-profdata, the profile runtime library or None) of an optimized build. Android: clang links its own profile runtime
    (the kit's lib/clang) and the driver names llvm-profdata (--profdata). PC: the package's pgo/tools."""
    tools = os.path.join(PGO_DIR, 'tools')
    exe = '.exe' if os.name == 'nt' else ''
    profdata = profdata or os.path.join(tools, 'llvm-profdata' + exe)
    runtime = None if TARGET else os.path.join(tools, 'libclang_rt.profile.a')
    if DARWIN and not TARGET:
        raise Fail('The optimized build is not available on macOS yet. Switch it off and press Set up again.')
    for p in [profdata] + ([runtime] if runtime else []):
        if not os.path.isfile(p):
            raise Fail('This package has no profile tools (%s), which the optimized build needs. Switch it off and press Set up '
                       'again.' % p)
    return profdata, runtime


def use_options(tune_cpu=False, optimize=False, profile=None, order=None, generate=None, runtime=None, profile_hash=None):
    """Re-binds CXXFLAGS and LINK_EXTRA for the player's build options (main() and check(), after use_target()); the same semantic
    flags, no fast-math. tune_cpu: -mcpu=native, stamped as native_cpu(). generate: the test version (-fprofile-generate, counter
    promotion off: it never finishes on some lifted units; pgo/profile_writer.cpp saves the counts to `generate`). profile: -O2 with
    the profile (cold code size-optimised and split off: Snapdragon 8 Gen 3 cycles per frame -10.7 %, -7.3 % at -O1), function
    sections, hot functions together; clang's warnings off but the mismatch ones (-Wbackend-plugin), which compile_all() counts.
    The player's files are named by content in stamps and cache keys (STAMP_FORM), so a moved game folder keeps them."""
    global CXXFLAGS, LINK_EXTRA, ZIG_LINK, OPTIONS, BASE_CXXFLAGS
    if BASE_CXXFLAGS is None:           # every call starts from the target's own flags (a build makes the test version first)
        BASE_CXXFLAGS = list(CXXFLAGS)
    flags = list(BASE_CXXFLAGS)
    STAMP_FORM.clear()
    link = []
    elf = TARGET or LINUX
    if tune_cpu:
        cpu, features = native_cpu(flags)
        flags = [f for f in flags if not f.startswith(('-march=', '-mcpu='))] + ['-mcpu=native']
        STAMP_FORM['-mcpu=native'] = '-mcpu=native:' + cpu
        if IFMA_CRASH_FEATURES <= features:
            flags.append('-mno-avx512ifma')
            print('Tune for this CPU: AVX-512 IFMA left out on this processor (%s): the compiler crashes with it (#1097)' % cpu.split(':')[0], flush=True)
    if generate:
        flags += ['-fprofile-generate=' + os.path.dirname(generate), '-mllvm', '-do-counter-promotion=false']
        STAMP_FORM['-fprofile-generate=' + os.path.dirname(generate)] = '-fprofile-generate'
        link += [WRITER_DEFINE % json.dumps(generate), os.path.join(PGO_DIR, 'profile_writer.cpp')]
        if runtime:                     # Zig links no profile runtime of its own
            link += [runtime, '-Wl,-u,__llvm_profile_runtime']
    if profile:
        flags = ['-O2' if f == '-O1' else '-Wno-everything' if f == '-w' else f for f in flags]
        flags += ['-Wbackend-plugin', '-fprofile-use=' + profile, '-ffunction-sections']
        STAMP_FORM['-fprofile-use=' + profile] = '-fprofile-use=' + profile_hash
        if elf:                         # ELF only: COFF has no split machine functions
            flags.append('-fsplit-machine-functions')
        # lld sorts by the call-graph profile; Android's clang also takes the order file (Zig drops --symbol-ordering-file)
        if order and TARGET:
            link += ['-Wl,--symbol-ordering-file=' + order, '-Wl,--no-warn-symbol-ordering']
    CXXFLAGS = flags
    LINK_EXTRA = link
    ZIG_LINK = [] if generate else ['-nostdlib++']
    OPTIONS = {'tune_cpu': tune_cpu, 'optimize': optimize, 'profile': profile_hash} if (tune_cpu or optimize) else {}


def stamped(flags):
    """The flags as stamps and cache keys see them (STAMP_FORM)."""
    return [STAMP_FORM.get(f, f) for f in flags]


# ObjCache: a one-line function declaration in a generated header ('void f_7100001000(Ctx *__restrict c);') and a C identifier
DECL_RE = re.compile(r'void\s+([A-Za-z_]\w*)\s*\([^;{}]*\)\s*;\s*$')
NAME_RE = re.compile(r'[A-Za-z_]\w*')
CREATE_NO_WINDOW = 0x08000000
BELOW_NORMAL = 0x00004000


def replace_file(src, dst):
    """Copy src over dst even when dst is read-only: a Homebrew dylib is 0444, and a player (or a test) may have put one
    there by hand, which made the copy fail with PermissionError and left the build half done."""
    try:
        os.remove(dst)
    except FileNotFoundError:
        pass
    except PermissionError:
        os.chmod(dst, 0o644)
        os.remove(dst)
    shutil.copy2(src, dst)


def _release_lock(path):
    try:
        os.remove(path)
    except OSError:
        pass


def _build_alive(pid):
    """Whether process `pid` is a live build: this Python, still running. Windows reuses process ids soon, so a lock left by a
    crashed build may name an unrelated process; the image path tells them apart. os.kill(pid, 0) is no test on Windows:
    signal 0 is CTRL_C_EVENT there, sent to a console process group."""
    if os.name != 'nt':
        try:
            os.kill(pid, 0)
        except ProcessLookupError:
            return False
        except PermissionError:
            return True
        return True
    import ctypes
    from ctypes import wintypes
    k = ctypes.WinDLL('kernel32', use_last_error=True)
    k.OpenProcess.restype = wintypes.HANDLE
    k.OpenProcess.argtypes = (wintypes.DWORD, wintypes.BOOL, wintypes.DWORD)
    k.GetExitCodeProcess.argtypes = (wintypes.HANDLE, ctypes.POINTER(wintypes.DWORD))
    k.QueryFullProcessImageNameW.argtypes = (wintypes.HANDLE, wintypes.DWORD, wintypes.LPWSTR, ctypes.POINTER(wintypes.DWORD))
    k.CloseHandle.argtypes = (wintypes.HANDLE,)
    h = k.OpenProcess(0x1000, False, pid)              # PROCESS_QUERY_LIMITED_INFORMATION
    if not h:       # gone; or a protected system process (limited query is open even to another user's elevated ones)
        return False
    try:
        code = wintypes.DWORD()
        if not k.GetExitCodeProcess(h, ctypes.byref(code)) or code.value != 259:     # STILL_ACTIVE
            return False
        buf = ctypes.create_unicode_buffer(32768)
        n = wintypes.DWORD(len(buf))
        if not k.QueryFullProcessImageNameW(h, 0, buf, ctypes.byref(n)):
            return True
        return os.path.normcase(buf.value) == os.path.normcase(os.path.abspath(sys.executable))
    finally:
        k.CloseHandle(h)


def _end_group_on_sigterm():
    """The launcher has SIGTERM sent here when it goes away (PR_SET_PDEATHSIG, Linux). End the whole build then, the lifter's
    workers and the compilers too, so none keeps writing into build/ under the next Set up. Only when this script leads its
    own process group, as the launcher starts it; run from a shell it keeps Python's default."""
    import signal
    if os.name == 'nt' or os.getpgid(0) != os.getpid():
        return
    signal.signal(signal.SIGTERM, lambda *_: os.killpg(0, signal.SIGKILL))


def say(kind, *parts):
    print('@' + kind + ' ' + ' '.join(str(p) for p in parts), flush=True)


def progress(phase, done, total, text):
    say('progress', phase, done, total, text)


@contextlib.contextmanager
def ticking(phase, text, every=5):
    """A step whose tools report nothing for minutes: says every few seconds how long it has been running, so nobody takes it for hung."""
    progress(phase, 0, 1, text)
    over, t0 = threading.Event(), time.time()

    def tick():
        while not over.wait(every):
            s = int(time.time() - t0)
            progress(phase, 0, 1, '%s (%d:%02d)' % (text, s // 60, s % 60))
    t = threading.Thread(target=tick, daemon=True)
    t.start()
    try:
        yield
    finally:
        over.set()
        t.join()


class Fail(Exception):
    pass


class Cancelled(Exception):
    pass


class Short(Exception):
    """The guard gave up: (what the PC is short of, 'memory' or 'drive'; a text). No Fail: nothing that is kept is damaged."""


def sha256(path):
    h = hashlib.sha256()
    with open(path, 'rb') as f:
        for b in iter(lambda: f.read(1 << 20), b''):
            h.update(b)
    return h.hexdigest()


def shipped_files(root):
    """The files this package ships under root, as paths relative to it, or None when it has no list (a development tree, the
    SDK folder). The release scripts write the list of recomp/ to recomp.files beside this script. An update replaces the files
    a package holds and never removes one an older release left behind (nxrecomp/program.py, gone since 0.9.1), so a walk of an
    updated install saw more files than a walk of the same release unpacked, and the two hashed differently."""
    if os.path.normcase(os.path.abspath(root)) != os.path.normcase(RECOMP):
        return None
    try:
        with open(os.path.join(HERE, 'recomp.files'), encoding='utf-8') as f:
            return {line.strip() for line in f if line.strip()}
    except OSError:
        return None


def counted_sha256(root, f):
    """The sha256 the file root/f counts with in tree_hash() (REMOVED, SAME_OUTPUT)."""
    if f in REMOVED:
        return REMOVED[f]
    have = sha256(os.path.join(root, *f.split('/')))
    rewrite, before = SAME_OUTPUT.get(f, (None, None))
    return before if have == rewrite else have


def tree_hash(root, rels):
    """One sha256 over the files under root/rel for each rel (a file or a folder, walked in sorted order): each file's path
    relative to root and its sha256. Python's bytecode caches are left out (the lifter's own runs write them), and so is a
    file in a folder that this package does not ship (shipped_files). REMOVED and SAME_OUTPUT files count as they were; a missing
    path counts as missing, so the hash still compares."""
    h = hashlib.sha256()
    shipped = shipped_files(root)
    for rel in rels:
        top = os.path.join(root, *rel.split('/'))
        if os.path.isfile(top):
            files = [rel]
        elif os.path.isdir(top):
            files = []
            for d, dirs, names in os.walk(top):
                dirs[:] = [x for x in dirs if x != '__pycache__']
                files += [os.path.relpath(os.path.join(d, n), root).replace('\\', '/') for n in names if not n.endswith('.pyc')]
            if shipped is not None:
                files = [f for f in files if f in shipped]
            files = set(files) | {f for f in REMOVED if f.startswith(rel + '/')}
        else:
            h.update(('%s\0missing\0' % rel).encode())
            continue
        for f in sorted(files):
            h.update(('%s\0%s\0' % (f, counted_sha256(root, f))).encode())
    return h.hexdigest()


def runtime_abi():
    """The ABI the executable links the runtime by, from sdk/pkp_rt_api.h. The library itself is not stamped: pkp loads it
    from its own folder (pkp_rt.dll, libpkp_rt.dylib), so a release that only fixes the runtime replaces that file and links
    nothing (the launcher copies it into the game folder before Play). Stamping the file made every such release ask for a
    full Set up."""
    try:
        with open(os.path.join(SDK, 'pkp_rt_api.h'), encoding='utf-8') as f:
            m = re.search(r'#define\s+PKP_RT_API\s+(\d+)', f.read())
        return 'api %s' % (m.group(1) if m else '?')
    except OSError:
        return 'api ?'


def tool_stamp():
    """The part of the build stamp this package decides: a release that changes any of it rebuilds pkp.exe."""
    # with a guest base, guest_layout.py makes the lifter's inputs, so it counts as part of the lifter
    lifter = tree_hash(RECOMP, LIFTER) + (' guest_layout ' + sha256(guest_layout.__file__) if GUEST_SLIDE else '')
    stamp = {'lifter': lifter, 'sites': tree_hash(RECOMP, sorted(SITES.values())), 'sdk': tree_hash(SDK, SDK_FILES),
             'runtime': runtime_abi(), 'cxxflags': stamped(CXXFLAGS), 'locals': LOCALS,
             'identity': IDENTITY if DARWIN else 0,
             'modules': [list(m) for m in MODULES],
             'modheader': hashlib.sha256(modheader.render(GAME.modules).encode()).hexdigest()}
    if TARGET:                           # Android: the forced include and the post-lift rewrite, as in module_stamp()
        stamp['native'] = tree_hash(RECOMP, ['native'])
    if OPTIONS:                          # only an optimized or tuned build has the key: the normal build's stamp stays as it was
        stamp['options'] = OPTIONS
    return stamp


def compiler_id():
    """The compiler for stamps and cache keys: the file hash of each part of COMPILER that is a file (the bundled Zig)."""
    return ','.join(sha256(c) if os.path.isfile(c) else c for c in COMPILER)


def no_future_dates(*folders):
    """Gives the files under folders that are dated later than now yesterday's date. A zip holds local times without a zone: a release
    built at 13:00 UTC and extracted at 08:00 in New York is five hours in the future. zig takes a source that new for one still being
    written and does not trust its cache entry; two of its threads that need the same one then wait on a lock their own process holds,
    without end (Windows: every link of such a package hung). The stamps here are of contents, so a date changes none of them."""
    now, dated, kept = time.time(), 0, 0
    todo = list(dict.fromkeys(folders))
    while todo:
        try:
            with os.scandir(todo.pop()) as entries:
                for e in entries:
                    if e.is_dir(follow_symlinks=False):
                        todo.append(e.path)
                    elif e.is_file(follow_symlinks=False) and e.stat().st_mtime > now:
                        try:
                            os.utime(e.path, (now - 86400, now - 86400))
                            dated += 1
                        except OSError:
                            kept += 1
        except OSError as e:
            print('file dates: %s' % e, flush=True)
    if dated or kept:
        print('file dates: %d files were dated in the future, %d could not be changed' % (dated + kept, kept), flush=True)


def lib_stamp(want, tools, compiler):
    """Everything the module libraries are made from: the stamp of the lift, compile and archive stages. The runtime and
    the SDK files are not in it (they only go into the link)."""
    stamp = {'format': FORMAT, 'main_build_id': want['main_build_id'], 'sha256': want['sha256'], 'compiler': compiler}
    stamp.update((k, tools[k]) for k in ('lifter', 'sites', 'cxxflags', 'locals', 'modules', 'native') if k in tools)
    return stamp


def module_stamp(name, nso, want, tools, compiler):
    """Everything one module's lift, objects and library are made from: its own stamp, so a change that leaves a module's
    inputs alone keeps its lift and its library. The dump's build ID and this module's NSO hash, the lifter, the compile
    flags, the locals mode, the module table, the compiler and the lifter's include/ tree (the object cache key reads it),
    and its own site list from the game. When unsure whether an input reaches a module, it belongs here: a stale lift is
    silently wrong code, an extra one only costs time."""
    return {'format': FORMAT, 'main_build_id': want['main_build_id'], 'nso': want['sha256'][nso], 'compiler': compiler,
            'lifter': tools['lifter'], 'include': tree_hash(RECOMP, ['include']), 'cxxflags': tools['cxxflags'],
            'locals': tools['locals'], 'modules': tools['modules'],
            'sites': tree_hash(RECOMP, [SITES[name]]) if name in SITES else '',
            **({'native': tree_hash(RECOMP, ['native'])} if TARGET else {})}


def kept_stamp(stamp):
    """A library or module stamp as read back, without the keys of the mods' hook plan older releases wrote ('mod_hooks',
    'mod_sites'), so the build of a player who updates stays current. A build made with a plan only has stops nothing uses."""
    return {k: v for k, v in stamp.items() if k not in ('mod_hooks', 'mod_sites')} if isinstance(stamp, dict) else None


def libs_current(lib, stamp):
    """Whether lib/ holds every module library, archived under exactly this stamp."""
    return kept_stamp(read_json(os.path.join(lib, 'stamp.json'))) == stamp and all(
        os.path.isfile(os.path.join(lib, 'pkp_%s.a' % m[0])) for m in MODULES)


class Layout:
    """Where a build reads and writes in a game folder: the executable (and on Linux and macOS the files link() puts beside it)
    in `dest`, the lift, obj and lib folders, state.json, zig-cache and done.json in `work`. The installed build,
    which the game plays from, has dest = the game folder and work = build/. A prepared one (prepared=True) has both in
    build/next/, so the installed build stays playable until --adopt moves it into place. Every build shares build/objcache
    (content-keyed), build/lock and build/cancel (one build per game folder at a time). folder: a build of its own there (the
    optimized build's test version, in build/pgo/gen), made like a prepared one but never adopted."""

    def __init__(self, game, prepared=False, folder=None):
        self.game = game
        self.build = os.path.join(game, 'build')
        self.prepared = prepared or bool(folder)
        self.work = folder or (os.path.join(self.build, NEXT) if prepared else self.build)
        self.dest = self.work if self.prepared else game

    def at(self, *parts):
        return os.path.join(self.work, *parts)


ASKED_EXEFS = None   # --exefs of this run (main()): the dump Set up or prepare builds from, before verify() has read it


def main_build_of(exefs):
    """The main build ID in exefs/main's NSO header (as verify() reads it), or None when it cannot be read."""
    try:
        with open(os.path.join(exefs, 'main'), 'rb') as f:
            head = f.read(0x60)
    except OSError:
        return None
    return head[0x40:0x54].hex() if head[:4] == b'NSO0' else None


def played_main_build(game):
    """The main build ID of the dump that is played: this run's --exefs, else [fs] exefs of the game folder's pkp.ini (relative
    to the game folder or absolute; --check and --adopt get no dump). None when neither can be read."""
    if ASKED_EXEFS:
        return main_build_of(ASKED_EXEFS)
    exefs = None
    try:
        with open(os.path.join(game, 'pkp.ini'), encoding='utf-8-sig', errors='replace') as f:
            section = ''
            for line in f:
                line = line.strip()
                if line.startswith('[') and line.endswith(']'):
                    section = line[1:-1].strip().lower()
                elif section == 'fs' and '=' in line:
                    k, v = line.split('=', 1)
                    if k.strip().lower() == 'exefs' and v.strip():
                        exefs = v.strip()
    except OSError:
        return None
    return main_build_of(os.path.join(game, exefs)) if exefs else None


def check(out, asked=None):
    """Whether the executable and done.json of the build `out` (a Layout) were made with this package's tools:
    (current, reason, relink). relink: not current, but its kept libraries match this package (the dump done.json names,
    lib_stamp()), so Set up only links again (minutes become seconds, and the launcher says so). asked: the options a Set up or
    prepare was started with (asked_options()); another choice than the build's is never current. --check has none: it judges the
    build by the options it was made with."""
    if not os.path.isfile(os.path.join(out.dest, EXE)):
        return False, '%s is not built yet' % EXE, False
    done = read_json(out.at('done.json'))
    if not isinstance(done, dict):
        return False, '%s has no finished build record' % EXE, False
    if done.get('format') != FORMAT or not isinstance(done.get('tools'), dict):
        return False, '%s was built by an older release' % EXE, False
    built_for = (done.get('main_build_id') or '')[:40].lower()
    if built_for and built_for != GAME.build_id.lower():      # an install of a release that still played an older game version
        return False, '%s was built from another game version than %s' % (EXE, GAME.version), False
    # the build must be of the game files that are played: this run's --exefs, else the ones pkp.ini names
    played = played_main_build(out.game)
    if played and built_for and played[:40].lower() != built_for:
        return False, 'the game files are another game version than %s was built for' % EXE, False
    made = done['tools'].get('options') or {}
    if asked is not None and asked != {k: bool(made.get(k)) for k in asked}:
        return False, 'the build options changed', False
    if made:
        why = built_options(out, done, done['tools']['options'])
        if why:
            return False, why, False
        pgo = load_pgo()
        if made.get('optimize') and not out.prepared and pgo.mismatched(out.at('done.json'), pgo.Store(out.game), pgo.key(done)):
            return False, 'the game code changed: the optimized build makes a new profile', False
    want = tool_stamp()
    changed = [k for k in want if done['tools'].get(k) != want[k]]
    relink = bool(changed) and libs_current(out.at('lib'), lib_stamp(done, want, compiler_id()))
    if changed:
        return False, 'this release changes ' + ', '.join(changed), relink
    return True, '%s matches this release' % EXE, False


def built_options(out, done, opts):
    """check(): the options a finished build was made with (use_options()), so tool_stamp() compares like with like. The reason it is
    out of date whatever the tools are, or None: an optimized build without its profile (an update prepared it before the play-test
    session ran), or whose profile is gone or was made again."""
    profile = order = None
    if opts.get('optimize'):
        store = load_pgo().Store(out.game)
        k = load_pgo().key(done)
        profile, order = store.profile(k), store.order(k)
        if not opts.get('profile') or not os.path.isfile(profile):
            return 'the optimized build has no profile yet: Set up makes it (a short automatic play-test)'
        if load_pgo().profile_hash(profile) != opts['profile']:
            return 'the optimized build\'s profile was made again'
    use_options(opts.get('tune_cpu', False), opts.get('optimize', False), profile, order if order and os.path.isfile(order) else None,
                profile_hash=opts.get('profile'))
    return None


def read_json(path):
    """The JSON in path, or None if it is missing or unreadable (a file cut short by a crash or power loss starts over)."""
    try:
        with open(path, encoding='utf-8') as f:
            return json.load(f)
    except (OSError, ValueError):
        return None


def write_json(path, value, durable=False):
    """Write through a temporary file and rename, so a stop mid-write never leaves half a file behind. durable: its data is on
    the disk before the rename (flush()), for a file a later run acts on without another check."""
    tmp = path + '.tmp'
    with open(tmp, 'w', encoding='utf-8') as f:
        json.dump(value, f, indent=1)
    if durable:
        flush(tmp)
    os.replace(tmp, path)


def flush(path):
    """Write path's data to the disk (FlushFileBuffers on Windows, fsync elsewhere). NTFS journals a rename and a file's size
    at once, its data later: after a power cut a file renamed a moment before can have its size and read as zeros."""
    with open(path, 'r+b') as f:
        os.fsync(f.fileno())


def flush_replace(tmp, path):
    """os.replace(tmp, path) once tmp's data is on the disk, so path is never there without it."""
    flush(tmp)
    replace_waiting(tmp, path)


def replace_waiting(src, dst):
    """os.replace within one drive, made to wait for a file the system holds a moment (a virus scanner, a game that just
    exited): Windows refuses those renames for a few hundred milliseconds. Elsewhere a refusal is one and is raised at once."""
    for i in range(40):
        try:
            os.replace(src, dst)
            return
        except PermissionError:
            if os.name != 'nt' or i == 39:
                raise
            time.sleep(0.25)


def whole_object(path):
    """Whether the object file path is there and does not end in 4 KiB of zero bytes. A COFF object ends with its symbol and
    string tables, never zeros; a power cut that kept the size but not the data leaves zeros there (seen: the data stopped at
    4 MiB, the last 700 KiB were zero, and the link failed on every symbol of the unit)."""
    try:
        size = os.path.getsize(path)
        with open(path, 'rb') as f:
            f.seek(max(0, size - 4096))
            tail = f.read()
    except OSError:
        return False
    return size > 0 and tail.count(0) != len(tail)


def nso_short(path):
    """How many bytes the NSO at path is shorter than its header says; 0 when it is complete or no NSO. Its three parts start at
    the file offsets of the headers at 0x10, 0x20 and 0x30; flag bit n says that part n takes its packed size (0x60 + 4 n)."""
    with open(path, 'rb') as f:
        head = f.read(0x70)
        size = os.fstat(f.fileno()).st_size
    if len(head) < 0x70 or head[:4] != b'NSO0':
        return 0
    words = struct.unpack('<28I', head)
    ends = (words[4 + 4 * n] + (words[24 + n] if words[3] >> n & 1 else words[6 + 4 * n]) for n in range(3))
    return max(0, max(ends) - size)


# main build IDs (first 16 bytes) of the older game versions: 2.0.1a, supported until 0.25, and one before it whose sources disagree on
# its number, so player text says "an older version" for both
OLDER_MAIN_BUILDS = ('76a489f3bd3642fa5e18bd83d32c98ba', '816c5358e8178d802fcec4a7ce5a741a')


def verify(exefs):
    """Checks the exefs against the supported build of dump_hashes.json ("builds" has that one entry) and returns the entry."""
    want = json.load(open(os.path.join(HERE, 'dump_hashes.json'), encoding='utf-8'))['builds'][0]
    missing = [n for n in want['sha256'] if not os.path.isfile(os.path.join(exefs, n))]
    if missing:
        raise Fail('The game files folder %s is missing %s. Pick the exefs of a complete dump.' % (exefs, ', '.join(missing)))
    with open(os.path.join(exefs, 'main'), 'rb') as f:
        head = f.read(0x60)
    if head[:4] != b'NSO0':
        raise Fail('exefs/main is not a decrypted NSO. Extract the game files with your own keys first (decrypted exefs and romfs).')
    bid = head[0x40:0x54].hex()
    if bid.startswith(OLDER_MAIN_BUILDS):
        raise Fail('These game files are from an older version. Update the game on your Switch 2 to %s, then dump again.' % want['version'])
    if bid != want['main_build_id']:
        raise Fail('This is a different version of the game (main build ID %s). This release needs version %s.' % (bid, want['version']))
    names = list(want['sha256'])
    for n in names:
        short = nso_short(os.path.join(exefs, n))
        if short:
            raise Fail('exefs/%s is %d bytes shorter than its own header says: the dump was copied in text mode, which damages it. '
                       'Copy the exefs folder again in binary mode (FileZilla: Transfer > Transfer type > Binary).' % (n, short))
    for i, n in enumerate(names):
        progress('verify', i, len(names), 'Checking your game files: %s' % n)
        got = sha256(os.path.join(exefs, n))
        if got != want['sha256'][n]:
            raise Fail('exefs/%s does not match the supported %s dump (sha256 %s). Re-dump the game, or check that the update %s is installed.'
                       % (n, want['version'], got, want['version']))
    progress('verify', len(names), len(names), 'Game files match %s' % want['version'])
    return want


def popen(cmd, **kw):
    # creation flags are Windows-only; on Linux the launcher lowered this script's priority, which its children inherit
    flags = CREATE_NO_WINDOW | BELOW_NORMAL if os.name == 'nt' else 0
    return subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, stdin=subprocess.DEVNULL,
                            creationflags=flags, **kw)


def _parents():
    """{process id: its parent's id} of the processes that run now (Linux, Android, macOS)."""
    parents = {}
    if os.path.isdir('/proc/self'):
        for pid in filter(str.isdigit, os.listdir('/proc')):
            try:
                with open('/proc/%s/stat' % pid, encoding='utf-8', errors='replace') as f:
                    parents[int(pid)] = int(f.read().rpartition(')')[2].split()[1])     # the name before it may hold anything
            except (OSError, ValueError, IndexError):        # ended meanwhile
                pass
        return parents
    out = subprocess.run(['/bin/ps', '-A', '-o', 'pid=,ppid='], capture_output=True, text=True, stdin=subprocess.DEVNULL).stdout
    for line in out.splitlines():
        pid, parent = line.split()
        parents[int(pid)] = int(parent)
    return parents


def _kill_below(top):
    """Ends every process that `top` started, directly or not. Each is stopped before the next look, `top` first, so none starts
    another one unseen and no number goes to a stranger: a stopped parent does not collect its children."""
    import signal
    held = [top]
    os.kill(top, signal.SIGSTOP)
    while True:
        parents = _parents()
        new = [pid for pid, parent in parents.items() if parent in held and pid not in held]
        if not new:
            break
        for pid in new:
            try:
                os.kill(pid, signal.SIGSTOP)
            except ProcessLookupError:
                pass
        held += new
    for pid in held[1:]:
        try:
            os.kill(pid, signal.SIGKILL)
        except ProcessLookupError:
            pass


def _end_marked(mark):
    """Ends every process with the environment entry `mark` (Runner.run) and returns when they are gone, 10 s at most. Linux only: the
    system may end just the first process of a tool there when memory runs out, and its workers would wait for it for ever."""
    import signal
    until = time.monotonic() + 10
    while os.path.isdir('/proc/self') and time.monotonic() < until:
        left = []
        for pid in filter(str.isdigit, os.listdir('/proc')):
            try:
                with open('/proc/%s/environ' % pid, 'rb') as f:
                    if mark.encode() in f.read().split(b'\0'):
                        os.kill(int(pid), signal.SIGKILL)
                        left.append(pid)
            except OSError:                  # not ours, or ended meanwhile (an ended one has no environment)
                pass
        if not left:
            return
        time.sleep(0.02)


def load_beside(name):
    """pkp_guard.py or zig_libs.py, loaded only where they are used: a phone's build (TARGET) has a budget and a compiler of its own, and
    its package neither file."""
    import importlib.util
    spec = importlib.util.spec_from_file_location(name, os.path.join(HERE, name + '.py'))
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def kill_tree(p):
    """Ends p and every process it started. zig runs its compiles and the link in child processes, and the lifter has a pool of
    workers. On Windows, killing only the parent left them running after a pause until the launcher closed (its job object): the next
    Set up then linked in a zig-cache they still held and wrote to (rmtree(ignore_errors) keeps what is open), next to a link they
    still ran (#841). Elsewhere the lifter's workers slept on and held the pipe Runner.run reads to its end, so a stopped build ended
    only when the launcher's patience did. taskkill walks the tree from p, so it runs while p is still alive; so does _kill_below."""
    if os.name == 'nt':
        subprocess.run(['taskkill', '/F', '/T', '/PID', str(p.pid)], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                       stdin=subprocess.DEVNULL, creationflags=CREATE_NO_WINDOW)
    elif p.poll() is None:
        try:
            _kill_below(p.pid)
        except (OSError, ValueError) as e:       # p itself still goes, below
            print('ending the processes of %d: %s' % (p.pid, e), flush=True)
    try:
        p.kill()
    except OSError:
        pass


def booked(mem, n):
    return mem[0] + mem[1] * n


class Runner:
    """Runs tool processes; kills them all, with what they started, when the cancel file appears. With a guard (guarded()) it also ends
    one when memory gets short."""

    def __init__(self, cancel_file):
        self.cancel_file = cancel_file
        self.procs = set()
        self.lock = threading.Lock()
        self.cancelled = False
        self.guard = None
        self.runs = 0
        threading.Thread(target=self._watch, daemon=True).start()

    def _watch(self):
        while True:
            if os.path.exists(self.cancel_file):
                self.cancelled = True
                with self.lock:
                    for p in list(self.procs):
                        kill_tree(p)
            if self.guard:
                self.guard.watch()
                with self.lock:
                    alone = [p for p in self.procs if p.poll() == -9]        # by the system: what it started is still there
                for p in alone:
                    _end_marked(p.mark)
            time.sleep(0.3)

    def guarded(self, jobs, folder):
        """This runner with a guard for at most `jobs` tools at once (pkp_guard.py)."""
        def give_up(what, text):
            raise Short(what, text)

        def end(p):
            kill_tree(p)
            _end_marked(p.mark)

        self.guard = load_beside('pkp_guard').Guard(jobs, folder, self.check, give_up, say, end)
        return self

    def steady(self, work, per_job, kept=0, workers=1):
        """work(workers); with a guard as many as have room, and again when it was ended for its memory. A Fail while memory is short is
        taken for that too, for a tool does not always say so, but not for ever."""
        if not self.guard:
            return work(workers)
        fails = 0

        def attempt(n):
            nonlocal fails
            try:
                return work(n)
            except Fail:
                fails += 1
                if fails < SHORT_TRIES and self.guard.may_be_memory():
                    raise self.guard.Stopped()
                raise
        return self.guard.steady(attempt, per_job, kept, workers)

    def check(self):
        if self.cancelled or os.path.exists(self.cancel_file):
            self.cancelled = True
            raise Cancelled()

    def run(self, cmd, env=None, cwd=None, on_line=None):
        self.check()
        mark = None
        if self.guard:                       # names the processes of this run: _end_marked()
            with self.lock:
                self.runs += 1
                mark = 'PKP_BUILD_RUN=%d.%d' % (os.getpid(), self.runs)
            env = dict(os.environ if env is None else env, PKP_BUILD_RUN=mark.partition('=')[2])
        p = popen(cmd, env=env, cwd=cwd)
        p.mark = mark
        with self.lock:
            self.procs.add(p)
        if self.guard:
            self.guard.began(p)
        tail = []
        for raw in p.stdout:
            line = raw.decode('utf-8', 'replace').rstrip()
            tail.append(line)
            del tail[:-30]
            if on_line:
                on_line(line)
        rc = p.wait()
        with self.lock:
            self.procs.discard(p)
        self.check()
        if self.guard:
            self.guard.ended(rc)
        return rc, '\n'.join(tail)


def game_sites(name, gen):
    """The game's own site list of module `name` as the lift reads it: the file under RECOMP, or with a guest base (GUEST_SLIDE) its
    copy moved there, in gen/guest-layout/."""
    path = os.path.join(RECOMP, *SITES[name].split('/'))
    if not GUEST_SLIDE:
        return path
    return guest_layout.move_sites(path, os.path.join(gen, 'guest-layout', name + '.sites'), GUEST_SLIDE)


def lift(runner, exefs, gen, jobs, skip=()):
    """One lifter process per module (the lifter itself runs `jobs` worker processes; with a guard at most what the free memory
    holds, LIFT_MEM_KEPT and LIFT_MEM_PER_JOB, and a module whose lifter was ended for its memory starts over). skip: modules whose
    kept library is current (module_stamp()): not lifted.

    A lifter worker that ends abruptly breaks the lifter's whole pool (BrokenProcessPool, #1190: a 0.23.1 PC stopped at 22%).
    The module is lifted again once with half the jobs, and so are the modules after it; a second break fails as before. With a guard
    that is one of its stops, down to one job, which has no pool.

    The launcher's bar: a module's share of the lift is its shard count (the shards are balanced by instruction count, so a
    module with ten times the shards is about ten times the work), and within a module the lifter reports its own passes
    (`@lift <done> <total> <text>`, --progress). Without that, the bar sat at one number for the whole of main, which is
    most of the lift, and Set up looked frozen."""
    todo = [m for m in MODULES if m[0] not in skip]
    halved = False
    total = sum(m[4] for m in todo) or 1
    at = 0
    for k, (name, nso, base, index, shards) in enumerate(todo):
        out = os.path.join(gen, name)
        marker = os.path.join(out, '.lifted')
        if os.path.isfile(marker):
            at += shards
            continue
        said = 'Translating the game code: %s (%d of %d)' % (name, k + 1, len(todo))
        progress('lift', at * 1000, total * 1000, said)
        args = ['lift', os.path.join(exefs, nso), out, '--name', name, '--base', hex(base), '--shards', str(shards),
                '--game', 'pkp', '--index', str(index), '--locals', LOCALS, '--progress']
        if name in SITES:
            args += ['--sites', game_sites(name, gen)]

        def on_line(line, at=at, shards=shards, said=said):
            if line.startswith('stall: '):   # the lifter's pass waits on a task (driver._results): into setup.log
                print('%s %s' % (name, line), flush=True)
                return
            if not line.startswith('@lift '):
                return
            _, done, whole, text = (line.split(' ', 3) + ['', '', ''])[:4]
            if done.isdigit() and whole.isdigit() and int(whole) > 0:
                progress('lift', int((at + shards * int(done) / int(whole)) * 1000), total * 1000, said + ', ' + text)

        def once(workers, out=out, args=args, on_line=on_line):
            if os.path.isdir(out):
                shutil.rmtree(out)
            os.makedirs(out)
            cmd = [sys.executable, '-I', os.path.abspath(__file__), '--lift-one', json.dumps(args + ['--jobs', str(workers)])]
            rc, tail = runner.run(cmd, cwd=RECOMP, on_line=on_line)
            if rc != 0 and runner.guard and ('BrokenProcessPool' in tail and workers > 1 or 'MemoryError' in tail):
                print('Translating with %d jobs ended: %s' % (workers, tail.rpartition('\n')[2]), flush=True)
                raise runner.guard.Stopped()
            return rc, tail

        while True:
            rc, tail = runner.steady(once, booked(LIFT_MEM_PER_JOB, shards), booked(LIFT_MEM_KEPT, shards), jobs)
            if rc == 0 or 'BrokenProcessPool' not in tail or halved or jobs < 2:
                break
            halved = True
            avail = free_memory()
            print('Translating %s: a worker process ended abruptly with %d jobs (%s MiB free now); translating %s and the '
                  'modules after it again with %d jobs' % (name, jobs, avail >> 20 if avail else 'unknown', name,
                                                           max(1, jobs // 2)), flush=True)
            jobs = max(1, jobs // 2)
        if rc != 0 and 'LiftStalled' in tail:
            raise Fail('Translating %s stopped: part of it did not finish for 20 minutes, so it was ended. Try again: it '
                       'continues where it stopped. If it stops again, send setup.log (its "stall:" lines say where).\n%s'
                       % (name, tail))
        if rc != 0 and 'BrokenProcessPool' in tail:
            raise Fail('Translating %s stopped: one of its worker processes ended abruptly with %d jobs (out of memory, or a '
                       'crash of an unstable CPU: Intel 13th/14th generation CPUs need the BIOS with Intel\'s microcode fix). '
                       'Try again: it continues where it stopped.\n%s' % (name, jobs, tail))
        if rc != 0:
            raise Fail('Translating %s failed (exit %d):\n%s' % (name, rc, tail))
        if TARGET:                           # Android: vector registers in locals, FCMP readers from operands (recomp/native)
            rc, tail = runner.run([sys.executable, '-I', os.path.join(RECOMP, 'native', 'postlift.py'), out], cwd=RECOMP)
            if rc != 0:
                raise Fail('Rewriting %s failed (exit %d):\n%s' % (name, rc, tail))
        for d, _, files in os.walk(out):     # the marker makes the sources trusted (flush())
            for n in files:
                flush(os.path.join(d, n))
        open(marker, 'w').write('ok\n')
        at += shards
    progress('lift', total * 1000, total * 1000, 'Game code translated')


def free_memory():
    """Available physical memory in bytes (Windows, Linux), or None."""
    if os.name != 'nt':
        try:
            with open('/proc/meminfo') as f:
                for line in f:
                    if line.startswith('MemAvailable:'):
                        return int(line.split()[1]) * 1024
        except (OSError, ValueError, IndexError):
            pass
        return None
    try:
        import ctypes

        class MS(ctypes.Structure):
            _fields_ = [('len', ctypes.c_uint32), ('load', ctypes.c_uint32)] + [(n, ctypes.c_uint64) for n in
                        ('total', 'avail', 'pagetotal', 'pageavail', 'virttotal', 'virtavail', 'extavail')]
        m = MS(len=ctypes.sizeof(MS))
        return m.avail if ctypes.windll.kernel32.GlobalMemoryStatusEx(ctypes.byref(m)) else None
    except (AttributeError, OSError):
        return None


def memory_jobs(what, jobs, mem_per_job, reserve=0):
    """jobs, lowered so that each has mem_per_job bytes of the free memory less reserve (at least 1). The numbers go to
    setup.log."""
    avail = free_memory()
    if not avail:
        print('%s: %d jobs (free memory unknown)' % (what, jobs), flush=True)
        return jobs
    capped = max(1, min(jobs, (avail - reserve) // mem_per_job))
    print('%s: %d jobs (%d asked, %d MiB free, %d MiB kept, %d MiB per job)'
          % (what, capped, jobs, avail >> 20, reserve >> 20, mem_per_job >> 20), flush=True)
    return capped


class IncludeView:
    """The lifter's headers (recomp/include) as one unit's compile sees them, for the object cache key: the hash of the
    preprocessed text of the '#include <...>' lines the unit has, under the same compiler and flags.

    The hash of the files themselves made every edit of a header a new key for every unit of the game: a comment, or a branch
    for another host, compiled all 280 units again on every PC. The preprocessor drops comments and the branches this target
    does not take, and -P drops the line markers.
    It runs in the include folder with '-I .', and the tool folders' paths are taken out of the text, so a moved install keeps
    its keys. If the preprocessor cannot run, the view is the hash of the files: more misses, never a stale hit."""

    def __init__(self, env, work):
        self.env = env
        self.work = work                  # a folder for the stub source (build/)
        self.memo = {}
        self.lock = threading.Lock()

    def view(self, names):
        with self.lock:
            if names not in self.memo:
                self.memo[names] = self._make(names)
            return self.memo[names]

    def _make(self, names):
        inc = os.path.join(RECOMP, 'include')
        try:
            stub = os.path.join(self.work, 'include-view.cpp')
            with open(stub, 'w', encoding='utf-8', newline='\n') as f:
                f.write(''.join('#include <%s>\n' % n for n in names))
            p = popen(COMPILER + CXXFLAGS + ['-I', '.', '-E', '-P', stub], env=self.env, cwd=inc)
            out = p.communicate()[0]
            os.remove(stub)
            if p.returncode == 0 and out:
                roots = [inc, self.work] + [os.path.dirname(c) for c in COMPILER if os.path.isfile(c)]
                for root in sorted(set(roots), key=len, reverse=True):
                    for form in (root, root.replace('\\', '/'), root.replace('\\', '\\\\')):
                        out = out.replace(form.encode('utf-8'), b'@')
                return 'pp ' + hashlib.sha256(out).hexdigest()
        except OSError:
            pass
        return 'files ' + tree_hash(RECOMP, ['include'])


class ObjCache:
    """Compiled objects kept by content, so a lifter or main.sites change recompiles only the translation units whose text changed.

    An entry is <key>-<size>.o in the cache folder. key = sha256 of KEY_SCHEME, the unit's source bytes, the part of the
    generated headers next to it that the unit can see (_header_view), the lifter headers it includes as the compiler sees them
    (IncludeView), the compiler (its file hash) and the flags. The compiler or the flags changing gives other keys, so nothing
    stale is ever hit. An entry is written to a .tmp file, flushed
    and renamed, and a hit must have exactly the size in its name and be whole_object(), so a cut-off write or a damaged file
    is a miss (and is deleted).
    Hits are copied out, never linked. The folder is trimmed to the size cap, least recently used first (a hit refreshes the
    entry's time). Any cache error is a miss."""

    def __init__(self, folder, cap_bytes, compiler_id, flags_text, includes):
        self.folder = folder
        self.cap = cap_bytes
        self.base = '\0'.join(['scheme %d' % KEY_SCHEME, compiler_id, flags_text])
        self.includes = includes          # IncludeView
        self.headers = {}                 # folder of the sources -> [(file name, other lines, {declared name: line})]
        self.lock = threading.Lock()
        self.hits = self.misses = 0
        os.makedirs(folder, exist_ok=True)

    def _headers(self, d):
        """The generated headers of a source folder, split into their function declarations (by name) and every other line."""
        with self.lock:
            if d not in self.headers:
                out = []
                for n in sorted(os.listdir(d)):
                    if n.endswith(('.h', '.hpp', '.inc')):
                        rest, decls = [], {}
                        with open(os.path.join(d, n), encoding='utf-8', newline='') as f:
                            for line in f:
                                m = DECL_RE.match(line)
                                if m:
                                    decls[m.group(1)] = line
                                else:
                                    rest.append(line)
                        out.append((n, ''.join(rest), decls))
                self.headers[d] = out
            return self.headers[d]

    def _header_view(self, src, text):
        """The headers as far as this unit is concerned: every line except the function declarations it never names.
        funcs.h declares every function of the module and every unit includes it, so one new function (a new midhook) would
        otherwise change the key of every unit of the module. A declaration the unit does not name cannot change its object:
        the lifter writes each guest call as the plain name (f_<addr>, u_<addr>, h_<name>), never pasted together in a macro."""
        headers = self._headers(os.path.dirname(src))
        named = set(NAME_RE.findall(text))
        for _, rest, _ in headers:      # a name the headers' other lines use (a macro, an inline) counts as named too
            named.update(NAME_RE.findall(rest))
        h = hashlib.sha256()
        for n, rest, decls in headers:
            h.update(('%s\0%s\0' % (n, rest)).encode())
            for name in sorted(named.intersection(decls)):
                h.update(decls[name].encode())
        return h.hexdigest()

    def key(self, src):
        with open(src, 'rb') as f:
            data = f.read()
        text = data.decode('utf-8', 'replace')
        h = hashlib.sha256()
        h.update(self.base.encode())
        h.update(b'\0' + self.includes.view(tuple(INCLUDE_RE.findall(text))).encode())
        h.update(b'\0' + self._header_view(src, text).encode() + b'\0')
        h.update(hashlib.sha256(data).hexdigest().encode())
        return h.hexdigest()

    def _find(self, key):
        try:
            for n in os.listdir(self.folder):
                if n.startswith(key + '-') and n.endswith('.o'):
                    return n
        except OSError:
            pass
        return None

    def fetch(self, key, dst):
        """Copy the cached object for key to dst (through dst + '.tmp'); False on a miss or a bad entry."""
        n = self._find(key)
        if n:
            src = os.path.join(self.folder, n)
            tmp = dst + '.tmp'
            try:
                want = int(n[len(key) + 1:-2])
                if want > 0 and os.path.getsize(src) == want and whole_object(src):
                    shutil.copyfile(src, tmp)
                    if os.path.getsize(tmp) == want:
                        flush_replace(tmp, dst)
                        os.utime(src)
                        self.hits += 1
                        return True
                    os.remove(tmp)
                else:
                    os.remove(src)        # not the size it says, or its end is zeros: damaged, never used
            except (OSError, ValueError):
                pass
        self.misses += 1
        return False

    def store(self, key, obj):
        try:
            size = os.path.getsize(obj)
            if size <= 0:
                return
            final = os.path.join(self.folder, '%s-%d.o' % (key, size))
            tmp = final + '.%d.tmp' % threading.get_ident()
            shutil.copyfile(obj, tmp)
            if os.path.getsize(tmp) != size:
                os.remove(tmp)
                return
            flush_replace(tmp, final)
        except OSError:
            pass

    def trim(self):
        """Delete leftover .tmp files, then the least recently used entries until the folder fits the cap."""
        try:
            items = []
            for n in os.listdir(self.folder):
                p = os.path.join(self.folder, n)
                if n.endswith('.tmp'):
                    os.remove(p)
                elif n.endswith('.o'):
                    st = os.stat(p)
                    items.append((st.st_mtime, st.st_size, p))
            total = sum(i[1] for i in items)
            for _, size, p in sorted(items):
                if total <= self.cap:
                    break
                os.remove(p)
                total -= size
        except OSError:
            pass


def make_cache(folder, cap_mb, compiler, env):
    """The object cache for this package's compiler (compiler_id()) and flags, or None when cap_mb is 0. env: the compile's
    environment (IncludeView's preprocessor runs in it)."""
    if cap_mb <= 0:
        return None
    try:
        flags = ' '.join(stamped(CXXFLAGS))
        # Android: the flags name the forced include (recomp/native/nx_native.h) by path only; its content and the headers it pulls in
        # go into the key too, so a changed nx_native*.h never reuses an object. Desktop keys are unchanged (no forced include there).
        if TARGET:
            flags += ' native=' + tree_hash(RECOMP, ['native'])
        return ObjCache(folder, cap_mb << 20, compiler, flags, IncludeView(env, os.path.dirname(folder)))
    except OSError:
        return None


def compile_all(runner, gen, obj, jobs, env, cache=None, skip=(), mem_per_job=0, count=None):
    """Compiles every unit of the modules not in skip. count: a function of one line of compiler output that returns how many
    functions it names as not matching the profile (pkp_pgo.count_mismatches); returns their sum (0 without count)."""
    units = []
    mismatched = [0]
    count_lock = threading.Lock()
    for name, _, _, _, shards in MODULES:
        if name in skip:
            continue
        d = os.path.join(gen, name)
        for f in sorted(os.listdir(d)):
            if f.endswith('.cpp'):
                units.append((name, os.path.join(d, f)))
    total = len(units)
    todo = []
    for name, src in units:
        o = os.path.join(obj, name, os.path.basename(src)[:-4] + '.o')
        if not whole_object(o):
            todo.append((name, src, o))
    done = total - len(todo)
    for name, _, _, _, _ in MODULES:
        if name not in skip:
            os.makedirs(os.path.join(obj, name), exist_ok=True)
    keys = {}
    if cache:
        rest = []
        for t in todo:
            keys[t[1]] = cache.key(t[1])
            if cache.fetch(keys[t[1]], t[2]):
                done += 1
            else:
                rest.append(t)
        todo = rest
    progress('compile', done, total, 'Compiling: %d of %d' % (done, total))
    # biggest first, so the long ones do not end up last on a single core
    todo.sort(key=lambda t: -os.path.getsize(t[1]))

    def one(t):
        name, src, o = t
        tmp = o + '.tmp'
        cmd = COMPILER + CXXFLAGS + ['-I', os.path.join(RECOMP, 'include'), '-I', os.path.dirname(src), '-c', src, '-o', tmp]
        found = []                       # of this run only: a compile that was ended runs again
        rc, tail = runner.run(cmd, env=env, on_line=(lambda line: found.append(count(line) or 0)) if count else None)
        if rc != 0:
            raise Fail('Compiling %s/%s failed (exit %d):\n%s' % (name, os.path.basename(src), rc, tail))
        flush_replace(tmp, o)
        with count_lock:
            mismatched[0] += sum(found)
        if cache:
            cache.store(keys[src], o)

    # with too many units at once memory runs out and clang dies on every unit with exit 541541187 (0x20474343: an uncaught
    # C++ exception, std::bad_alloc). A guard looks before each unit and while they run (COMPILE_MEM); a phone's build looks once and
    # gives a job 1 GiB, or what it sets itself (--mem-per-job-mb). A unit that still fails is compiled again below.
    if not runner.guard:
        jobs = memory_jobs('Compiling', jobs, mem_per_job or 1 << 30)
    failed = []

    def steadily(t):
        """What went wrong, or None."""
        try:
            runner.steady(lambda _: one(t), mem_per_job or booked(COMPILE_MEM, os.path.getsize(t[1])))
        except Fail as e:
            return str(e)

    with ThreadPoolExecutor(max_workers=jobs) as ex:
        pending = {ex.submit(steadily, t): t for t in todo}
        try:
            while pending:
                fin, _ = wait(pending, return_when=FIRST_COMPLETED)
                for f in fin:
                    t = pending.pop(f)
                    if f.result():
                        failed.append(t)
                        continue
                    done += 1
                    progress('compile', done, total, 'Compiling: %d of %d' % (done, total))
        except BaseException:
            for f in pending:
                f.cancel()
            raise
    for t in failed:                     # again one at a time with all the memory: only a failure here is real
        err = steadily(t)
        if err:
            raise Fail(err)
        done += 1
        progress('compile', done, total, 'Compiling: %d of %d' % (done, total))
    if cache:
        cache.trim()
    return mismatched[0]


def clear_high_entropy_va(exe):
    """pkp.exe keeps host allocations low (the guest ranges at 0x71_0000_0000 must stay free): no high-entropy ASLR,
    as /HIGHENTROPYVA:NO does for the clang-cl build. zig's linker has no flag for it, so clear the PE bit."""
    with open(exe, 'r+b') as f:
        f.seek(0x3c)
        pe = int.from_bytes(f.read(4), 'little')
        f.seek(pe + 24)
        if f.read(2) != b'\x0b\x02':
            raise Fail('pkp.exe is not a PE32+ image')
        off = pe + 24 + 70
        f.seek(off)
        dc = int.from_bytes(f.read(2), 'little') & ~0x20
        f.seek(off)
        f.write(dc.to_bytes(2, 'little'))


def archive(runner, obj, lib, stamp, env, mod_stamps, skip=()):
    """One library per module (lib/pkp_<name>.a) from the objects, except the modules in skip (their kept library is current),
    then lib/MODULE_STAMPS (each module's module_stamp()) and lib/stamp.json. The old stamps go first and the new ones are
    written last, so a stop or failure in between leaves libraries that are never taken as current."""
    os.makedirs(lib, exist_ok=True)
    for f in ('stamp.json', MODULE_STAMPS):
        if os.path.isfile(os.path.join(lib, f)):
            os.remove(os.path.join(lib, f))
    for name, _, _, _, _ in MODULES:
        if name in skip:
            continue
        a = os.path.join(lib, 'pkp_%s.a' % name)
        if os.path.isfile(a):
            os.remove(a)
        objs = sorted(os.path.join(obj, name, f) for f in os.listdir(os.path.join(obj, name)) if f.endswith('.o'))
        if DARWIN:
            # Apple's ar has no response files; a module's object list stays well inside ARG_MAX.
            rc, tail = runner.run([AR, 'rcs', a] + objs, env=env)
        else:
            rsp = os.path.join(obj, '%s.rsp' % name)
            # UTF-8, not the ANSI code page: zig ar reads the response file as UTF-8, so a game folder path with non-ASCII
            # characters (an accented user name) failed the archive step.
            with open(rsp, 'w', encoding='utf-8') as f:
                f.write('\n'.join('"%s"' % p.replace('\\', '/') for p in objs))
            rc, tail = runner.run(ARCHIVER + ['rcs', a, '@' + rsp], env=env)
        if rc != 0:
            raise Fail('Archiving %s failed (exit %d):\n%s' % (name, rc, tail))
        flush(a)                          # the stamps below make it trusted
    write_json(os.path.join(lib, MODULE_STAMPS), mod_stamps)
    write_json(os.path.join(lib, 'stamp.json'), stamp)


def write_identity(lib, game):
    """macOS: the Info.plist that gives pkp an identity of its own, returned as the path to link into __TEXT,__info_plist.

    Metal keeps compiled shaders in a cache per program identity: a folder of numbered files (functions.data, functions1.data ...)
    under DARWIN_USER_CACHE_DIR, where a process takes the first file no other running process of that identity holds and looks
    only in that file. A binary without an identity shares its folder with every other program outside an app bundle, so whenever
    one of those runs the game gets a different file than the one Set up filled and compiles every pipeline again while it loads
    (KosmicKrisp's VkPipelineCache keeps only MSL source, and MoltenVK's cache does not cover Metal's own compilation). The
    identifier is per game folder, so two installs never fight over one cache file."""
    ident = '%s.%s' % (APP_ID, hashlib.sha256(os.path.abspath(game).encode('utf-8')).hexdigest()[:12])
    path = os.path.join(lib, 'gen', 'Info.plist')
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, 'w', encoding='utf-8', newline='\n') as f:
        f.write('<?xml version="1.0" encoding="UTF-8"?>\n'
                '<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">\n'
                '<plist version="1.0">\n<dict>\n'
                '    <key>CFBundleIdentifier</key><string>%s</string>\n'
                '    <key>CFBundleName</key><string>PKPal</string>\n'
                '    <key>CFBundleExecutable</key><string>pkp</string>\n'
                '    <key>CFBundlePackageType</key><string>APPL</string>\n'
                '    <key>CFBundleShortVersionString</key><string>%s</string>\n'
                '</dict>\n</plist>\n' % (ident, os.environ.get('PKP_VERSION', '0')))
    return path


def link(runner, lib, out, env):
    """Links the executable of the build `out` (a Layout) from the libraries in lib, with the files it needs beside it.
    Returns (the executable, every file written in out.dest as a path relative to it, the executable first)."""
    libs = [os.path.join(lib, 'pkp_%s.a' % m[0]) for m in MODULES]
    exe = EXE
    tmp = os.path.join(lib, exe)
    modheader.write(GAME.modules, os.path.join(lib, 'gen', 'nx_modules.gen.h'))     # the module list pkp_stub.cpp includes
    if TARGET:
        # Android: a shared library SDL dlopens from app storage and calls SDL_main in (pkp_stub_android.cpp, which runs pkp_stub.cpp's
        # main, renamed, on a thread with the desktop main stack). The version script (pkpgame_android.ver, also the developer
        # build's) exports only SDL_main and pkp_rt_api: otherwise the lifted functions become dynamic symbols (a huge .dynsym,
        # calls through the PLT, a slow dlopen). 16 KiB pages (Android 15 devices may use them); --no-undefined: what libpkp_rt.so
        # and libc do not define fails here, not at dlopen on the phone.
        stubs = [os.path.join(SDK, f) for f in SDK_FILES if f.endswith('.cpp')]
        cmd = list(COMPILER) + CXXFLAGS + ['-Dmain=pkp_stub_main', '-I', SDK, '-I', os.path.join(lib, 'gen')] + stubs + libs + [
            os.path.join(SDK, RUNTIME_LIB), '-shared', '-o', tmp, '-Wl,-soname,' + exe,
            '-Wl,--version-script,' + os.path.join(SDK, 'pkpgame_android.ver'), '-Wl,-z,max-page-size=16384', '-Wl,--no-undefined',
            '-Wl,--strip-debug', '-Wl,--build-id=sha1', '-Wl,-z,noexecstack', '-Wl,-z,relro', '-Wl,-z,now'] + LINK_EXTRA
        rc, tail = runner.run(cmd, env=env, cwd=SDK)
        if rc != 0:
            raise Fail('Linking %s failed (exit %d):\n%s' % (exe, rc, tail))
    elif DARWIN:
        # Apple clang, the runtime dylib next to the exe (@rpath), and the guest segment in the Mach-O header afterwards.
        # __info_plist is the executable's own identity (write_identity): Metal's shader cache is keyed on it.
        cmd = list(CLANGXX) + CXXFLAGS + ['-I', SDK, '-I', os.path.join(lib, 'gen'), os.path.join(SDK, 'pkp_stub.cpp')] + libs + [
            os.path.join(SDK, RUNTIME_LIB), '-o', tmp, '-Wl,-stack_size,0x8000000', '-Wl,-rpath,@executable_path',
            '-Wl,-sectcreate,__TEXT,__info_plist,' + write_identity(lib, out.game),
            # guest_segment.py adds a load command for __GUEST after the link, which needs room in the header.
            '-Wl,-headerpad,0x4000']
        rc, tail = runner.run(cmd, env=env, cwd=SDK)
        if rc != 0:
            raise Fail('Linking %s failed (exit %d):\n%s' % (exe, rc, tail))
        rc, tail = runner.run([sys.executable, os.path.join(SDK, 'guest_segment.py'), tmp], env=env)
        if rc != 0:
            raise Fail('Reserving the guest address space failed (exit %d):\n%s' % (rc, tail))
    elif LINUX:
        # Zig targeting x86_64-linux-gnu or aarch64-linux-gnu. The exe finds libpkp_rt.so next to itself (-rpath $ORIGIN, the
        # ELF equivalent of @executable_path). The main thread's 128 MiB stack (the Windows /STACK, the Mach-O -stack_size) comes
        # from the runtime raising RLIMIT_STACK before main (os_posix_thread.cpp raise_main_stack): glibc ignores the PT_GNU_STACK size
        # below for the main thread.
        # --strip-debug: Zig's Linux output carries full DWARF (1.4 GB against 278 MB stripped); the symbol table stays, so the
        # crash reporter's host frames still resolve.
        cmd = list(COMPILER) + CXXFLAGS + ['-I', SDK, '-I', os.path.join(lib, 'gen'), os.path.join(SDK, 'pkp_stub.cpp')] + libs + [
            os.path.join(SDK, RUNTIME_LIB), '-o', tmp, '-Wl,-rpath,$ORIGIN', '-Wl,-z,stack-size=134217728', '-Wl,--strip-debug'] + ZIG_LINK + LINK_EXTRA
        rc, tail = runner.run(cmd, env=env, cwd=SDK)
        if rc != 0:
            raise Fail('Linking %s failed (exit %d):\n%s' % (exe, rc, tail))
    else:
        cmd = [ZIG, 'c++', '-target', 'x86_64-windows-gnu', '-mcpu=x86_64+cx16', '-O1', '-fno-exceptions', '-fno-rtti', '-I', SDK, '-I', os.path.join(lib, 'gen'),
               os.path.join(SDK, 'pkp_stub.cpp'), os.path.join(SDK, 'pkp.rc')] + libs + [os.path.join(SDK, RUNTIME_LIB),
               '-o', tmp, '-Wl,--stack,134217728', '-Wl,--subsystem,windows'] + ZIG_LINK + LINK_EXTRA
        rc, tail = runner.run(cmd, env=env, cwd=SDK)
        if rc != 0:
            raise Fail('Linking pkp.exe failed (exit %d):\n%s' % (rc, tail))
        clear_high_entropy_va(tmp)
    dst = os.path.join(out.dest, exe)
    flush_replace(tmp, dst)                             # done.json then makes it trusted (check())
    written = [exe]

    def beside(src, rel):
        os.makedirs(os.path.dirname(os.path.join(out.dest, rel)), exist_ok=True)
        replace_file(src, os.path.join(out.dest, rel))
        written.append(rel)
    if (DARWIN or LINUX) and not TARGET:      # Android: the runtime and the assets are in the APK and the data folder
        # The exe loads the runtime from its own folder (-rpath @executable_path / $ORIGIN), as pkp.exe finds pkp_rt.dll beside it.
        beside(os.path.join(SDK, RUNTIME_LIB), RUNTIME_LIB)
        if DARWIN:
            # volk dlopen()s libvulkan.1.dylib from the same place: the package ships MoltenVK under that name. Linux uses the
            # system Vulkan loader and its ICDs, so there is nothing to copy.
            vulkan = os.path.join(SDK, 'libvulkan.1.dylib')
            if os.path.isfile(vulkan):
                beside(vulkan, 'libvulkan.1.dylib')
        # What the game reads next to its executable: the keyboard and mouse prompt icons (pkp_kbm.cpp, without them the
        # prompts keep the game's own Switch sprites), the shared font and the button icons.
        icons = os.path.join(SDK, 'kbm_icons')
        if os.path.isdir(icons):
            for f in sorted(os.listdir(icons)):
                if f.endswith('.png'):
                    beside(os.path.join(icons, f), 'assets/kbm_icons/' + f)
        font = os.path.join(SDK, 'fonts', 'DejaVuSans.ttf')
        if os.path.isfile(font):
            beside(font, 'fonts/DejaVuSans.ttf')
        # The button icon pack (F1 > Controls, button icons) lies in the package's assets/, two folders above this script. The game
        # folder may be another one (on macOS it always is), so the pack goes beside the executable, where the runtime looks.
        pack = os.path.join(HERE, os.pardir, os.pardir, 'assets', 'prompts', 'prompt_icons.pak')
        if os.path.isfile(pack):
            beside(pack, 'prompts/prompt_icons.pak')
    progress('link', 1, 1, '%s built' % exe)
    return dst, written


def seed_lib(out):
    """A prepared build starts from the installed module libraries, as Set up again does: a module whose library is current
    keeps it (module_stamp()), and a release that changes only the runtime or the SDK only links. Hard links, so they cost no
    time and no disk space (a copy where the drive has none). Nothing writes a library or a stamp in place (archive() and
    write_json() write new files), so the installed ones never change through them; the link's own by-products (a .pdb, an
    import library) are not taken, the linker may write those in place. Only for a lib/ not started yet: one a stopped
    prepare left keeps its own state."""
    src, dst = os.path.join(out.build, 'lib'), out.at('lib')
    if os.path.isdir(dst) or not os.path.isdir(src):
        return
    tmp = dst + '.tmp'
    shutil.rmtree(tmp, ignore_errors=True)
    os.makedirs(tmp)
    for n in os.listdir(src):
        f = os.path.join(src, n)
        if os.path.isfile(f) and (n.endswith('.a') or n in ('stamp.json', MODULE_STAMPS)):
            try:
                os.link(f, os.path.join(tmp, n))
            except OSError:
                shutil.copy2(f, os.path.join(tmp, n))
                flush(os.path.join(tmp, n))
    os.replace(tmp, dst)


def _under(root, rel):
    return os.path.join(root, *rel.split('/'))


def _remove(path):
    if os.path.isdir(path) and not os.path.islink(path):
        shutil.rmtree(path)
    elif os.path.lexists(path):
        os.remove(path)


def _move(src, dst):
    """replace_waiting into a folder that may not be there yet."""
    os.makedirs(os.path.dirname(dst), exist_ok=True)
    replace_waiting(src, dst)


def _adopt_moves(game, journal):
    """The moves of an adoption, each done only if it is still to do, so a run cut off anywhere (a power cut) is finished by
    running them again: the old done.json first (moved aside, the installed build reads as unfinished until the end), then
    each item (the old one to build/prev, the prepared one into place), the new done.json last. Renames only, within the game
    folder's drive: seconds, and no step needs disk space. Every file moved was flushed when it was written.
    journal: {'items': [[path under build/next, path under the game folder]], 'outputs': the prepared build's OUTPUTS}."""
    build = os.path.join(game, 'build')
    nxt, prev = os.path.join(build, NEXT), os.path.join(build, PREV)
    if os.path.lexists(os.path.join(nxt, 'done.json')) and os.path.lexists(os.path.join(build, 'done.json')):
        _remove(os.path.join(prev, 'done.json'))
        _move(os.path.join(build, 'done.json'), os.path.join(prev, 'done.json'))
    for src, dst in journal['items']:
        s, d = _under(nxt, src), _under(game, dst)
        if not os.path.lexists(s):
            continue
        if os.path.lexists(d):
            _remove(_under(prev, src))
            _move(d, _under(prev, src))
        _move(s, d)
    if os.path.lexists(os.path.join(nxt, 'done.json')):
        _move(os.path.join(nxt, 'done.json'), os.path.join(build, 'done.json'))
    os.makedirs(prev, exist_ok=True)
    write_json(os.path.join(prev, ADOPTED), journal, durable=True)
    os.remove(os.path.join(build, ADOPTING))
    shutil.rmtree(nxt, ignore_errors=True)


def finish_adoption(game):
    """An adoption cut off (a power cut, a crash) is finished before anything else runs in the game folder. True if there was one."""
    journal = read_json(os.path.join(game, 'build', ADOPTING))
    if not isinstance(journal, dict) or not isinstance(journal.get('items'), list):
        return False
    print('Finishing an earlier adoption of a prepared build', flush=True)
    _adopt_moves(game, journal)
    return True


def adopt(game):
    """--adopt: moves a finished build/next/ into place, the build it replaces to build/prev/ (for --revert). Refused unless
    build/next/ is current with these tools (check()); nothing to do when there is none and the installed build already is."""
    finish_adoption(game)
    nxt = Layout(game, prepared=True)
    if not os.path.isdir(nxt.work) and check(Layout(game))[0]:
        progress('finish', 1, 1, '%s already matches this release' % EXE)
        return 0
    current, reason, _ = check(nxt)
    if not current:
        raise Fail('The prepared game code cannot be put in place (%s). Nothing was changed.' % reason)
    outputs = read_json(nxt.at(OUTPUTS))
    if not isinstance(outputs, list) or not all(isinstance(f, str) for f in outputs):
        raise Fail('The prepared game code has no list of its files. Nothing was changed.')
    items = [['lib', 'build/lib']] + [[f, f] for f in outputs]
    journal = {'items': items, 'outputs': outputs}
    shutil.rmtree(os.path.join(nxt.build, PREV), ignore_errors=True)
    write_json(os.path.join(nxt.build, ADOPTING), journal, durable=True)
    _adopt_moves(game, journal)
    progress('finish', 1, 1, '%s is in place' % EXE)
    return 0


def revert(game):
    """--revert: puts the build the last --adopt replaced back (the launcher's update could not finish), and the adopted one
    back in build/next/. Its done.json moves first and the old one is restored last: a revert cut off reads as an unfinished
    build, which Set up builds again, never as a current one."""
    finish_adoption(game)
    build = os.path.join(game, 'build')
    nxt, prev = os.path.join(build, NEXT), os.path.join(build, PREV)
    journal = read_json(os.path.join(prev, ADOPTED))
    if not isinstance(journal, dict) or not isinstance(journal.get('items'), list):
        raise Fail('There is no earlier game build to put back.')
    if os.path.lexists(os.path.join(build, 'done.json')):
        _remove(os.path.join(nxt, 'done.json'))
        _move(os.path.join(build, 'done.json'), os.path.join(nxt, 'done.json'))
    for src, dst in journal['items']:
        d, b, s = _under(game, dst), _under(prev, src), _under(nxt, src)
        if os.path.lexists(d):
            _remove(s)
            _move(d, s)
        if os.path.lexists(b):
            _move(b, d)
    write_json(os.path.join(nxt, OUTPUTS), journal.get('outputs', []), durable=True)     # build/next/ can be adopted again
    os.remove(os.path.join(prev, ADOPTED))
    if os.path.lexists(os.path.join(prev, 'done.json')):
        _move(os.path.join(prev, 'done.json'), os.path.join(build, 'done.json'))
    shutil.rmtree(prev, ignore_errors=True)
    progress('finish', 1, 1, 'The earlier %s is back in place' % EXE)
    return 0


_lock_fd = None         # take_lock's open lock file: closed (by the system) when this process ends


def _flock(lock_file):
    """Takes lock_file as a system lock. True: held; False: another process holds it; None: this drive has no such locks."""
    global _lock_fd
    import fcntl
    while True:
        fd = os.open(lock_file, os.O_RDWR | os.O_CREAT, 0o644)
        try:
            fcntl.flock(fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except BlockingIOError:
            os.close(fd)
            return False
        except OSError:
            os.close(fd)
            return None
        try:
            same = os.fstat(fd).st_ino == os.stat(lock_file).st_ino
        except FileNotFoundError:
            same = False
        if same:                # not the file of a build that ended, and removed it, between the open and the lock
            os.ftruncate(fd, 0)
            os.write(fd, str(os.getpid()).encode())
            _lock_fd = fd
            return True
        os.close(fd)


def take_lock(build):
    """One build at a time per game folder: two used to wipe lift/ and obj/ under each other (the stamp check clears them),
    which showed up as a compiler error on a source that had just been generated. Returns the lock file.
    Off Windows the system holds the lock (flock) and drops it however this process ends; the process number in the file only
    decides on a drive without such locks, where a number used again by another program reads as a build still running."""
    lock_file = os.path.join(build, 'lock')
    if os.name != 'nt':
        held = _flock(lock_file)
        if held:
            return lock_file
        if held is False:
            raise Fail('Another Set up is building this game folder already.')
    if os.path.exists(lock_file):
        try:
            pid = int(open(lock_file).read().strip() or 0)
        except (OSError, ValueError):
            pid = 0
        if pid and pid != os.getpid() and _build_alive(pid):
            raise Fail('Another Set up is building this game folder already (process %d).' % pid)
    open(lock_file, 'w').write(str(os.getpid()))
    return lock_file


def exclusive(game, work):
    """Runs work(cancel_file) holding the game folder's lock and turns its end into the exit code and the launcher's line:
    0 done, 1 error (@error), 2 cancelled (@cancelled)."""
    build = os.path.join(game, 'build')
    lock_file = None
    try:
        os.makedirs(build, exist_ok=True)
        cancel_file = os.path.join(build, 'cancel')
        if os.path.exists(cancel_file):
            os.remove(cancel_file)
        lock_file = take_lock(build)
        _end_group_on_sigterm()
        return work(cancel_file)
    except Cancelled:
        say('cancelled', 'Build paused. Set up again continues where it stopped.')
        return 2
    except Short as e:
        say('short', e.args[0])
        say('error', e.args[1])
        return 1
    except Fail as e:
        say('error', str(e).replace('\n', '\\n'))
        return 1
    except Exception as e:            # an unexpected failure: say what it was, plainly
        say('error', '%s: %s' % (type(e).__name__, str(e).replace('\n', '\\n')))
        return 1
    finally:
        if lock_file:
            _release_lock(lock_file)


def build(a, out, cancel_file, count=None, cache=True):
    """Verifies the dump, lifts, compiles, archives and links the build `out` (a Layout); 0 when it is done. count: see compile_all
    (done.json keeps the sum as profile_mismatched); cache: False keeps the objects out of build/objcache (the test version's would
    push the game's own out of it)."""
    t0 = time.time()
    mismatched = 0
    times = {}
    # The link needs the runtime library from the package's sdk folder. A payload staged without it fails at the link,
    # after the lift and the compile: say so now instead.
    if DARWIN:
        if subprocess.run(['xcrun', '--find', 'clang++'], capture_output=True).returncode != 0:
            raise Fail('Apple clang was not found: run "xcode-select --install" and press Set up again.')
    elif not os.path.isfile(COMPILER[0]):
        raise Fail('The bundled compiler is missing (%s). Extract the release zip again.' % COMPILER[0])
    want = verify(a.exefs)
    rt_path = os.path.join(SDK, RUNTIME_LIB)
    print('runtime: %s, for game %s (main build %s)' % (RUNTIME_LIB, GAME.version, want['main_build_id']), flush=True)
    if not os.path.isfile(rt_path):
        if TARGET:   # the Android app links its own copies into sdk/ (tools/android/ondevice/driver/recompia_build.py)
            raise Fail('The app is missing %s, which the link needs: install the app again.' % RUNTIME_LIB)
        raise Fail('The package is missing %s, which the link needs: extract the release zip again, or copy the runtime '
                   'library into %s.' % (RUNTIME_LIB, os.path.dirname(rt_path)))
    tools = tool_stamp()
    stamp = {'format': FORMAT, 'main_build_id': want['main_build_id'], 'sha256': want['sha256'], 'tools': tools}
    compiler = compiler_id()
    libstamp = lib_stamp(want, tools, compiler)
    times['verify'] = round(time.time() - t0, 1)
    runner = Runner(cancel_file)
    if not TARGET:                       # Android: the on-device driver chose --jobs from the phone's own budget
        a.jobs = runner.guarded(a.jobs, out.build).guard.most
    env = dict(os.environ)
    zig_libs = None if DARWIN or TARGET else load_beside('zig_libs')
    if not DARWIN:
        # zig's cache of our objects lasts one run, as after linking: a stopped run's can hold an object a power cut left as zeros
        # under a manifest that survived, which zig hands back as compiled. The objects themselves are kept in obj/ and objcache/.
        # Its global cache holds the libraries it makes for itself: those stay, checked (zig_libs.py)
        zig_cache = out.at('zig-cache')
        shutil.rmtree(zig_cache, ignore_errors=True)
        env['ZIG_LOCAL_CACHE_DIR'] = env['ZIG_GLOBAL_CACHE_DIR'] = zig_cache
        if zig_libs:
            env['ZIG_GLOBAL_CACHE_DIR'] = zig_libs.opened(os.path.join(out.build, 'zig-libs'), compiler)
        no_future_dates(HERE, os.path.dirname(COMPILER[0]), env['ZIG_GLOBAL_CACHE_DIR'])
    gen, obj, lib = out.at('lift'), out.at('obj'), out.at('lib')
    reuse = libs_current(lib, libstamp)
    if reuse:                        # only the runtime or the SDK files changed: link the kept libraries again
        progress('lift', len(MODULES), len(MODULES), 'Game code unchanged')
        progress('compile', 1, 1, 'Game code unchanged')
    else:
        # the lift and obj folders belong to the modules' stamps in state.json: a module whose stamp changed (or with no
        # readable state, or one from an older release) starts over, the others keep their lift and objects. A module
        # whose kept library has its current stamp is not lifted or compiled at all
        state_p = out.at('state.json')
        state = read_json(state_p)
        state = state if isinstance(state, dict) else {}
        mod_stamps = {name: module_stamp(name, nso, want, tools, compiler) for name, nso, _, _, _ in MODULES}
        old = state.get('modules') if isinstance(state.get('modules'), dict) else {}
        for name in mod_stamps:
            if kept_stamp(old.get(name)) != mod_stamps[name]:
                for d in (gen, obj):
                    shutil.rmtree(os.path.join(d, name), ignore_errors=True)
        write_json(state_p, {'modules': mod_stamps})
        kept = read_json(os.path.join(lib, MODULE_STAMPS))
        kept = kept if isinstance(kept, dict) else {}
        skip = {n for n in mod_stamps if kept_stamp(kept.get(n)) == mod_stamps[n] and os.path.isfile(os.path.join(lib, 'pkp_%s.a' % n))}
        for n in sorted(skip):
            print('Game code of %s unchanged: its kept library is used' % n, flush=True)
        t = time.time()
        lift(runner, a.exefs, gen, a.jobs, skip)
        times['lift'] = round(time.time() - t, 1)
        t = time.time()
        mismatched = compile_all(runner, gen, obj, a.jobs, env,
                                 make_cache(os.path.join(out.build, 'objcache'), a.cache_mb if cache else 0, compiler, env), skip,
                                 (a.mem_per_job_mb or 0) << 20, count)
        times['compile'] = round(time.time() - t, 1)
    t = time.time()
    try:
        with ticking('link', 'Linking %s' % EXE):
            if not reuse:
                runner.steady(lambda _: archive(runner, obj, lib, libstamp, env, mod_stamps, skip), LINK_MEM)
            exe, written = runner.steady(lambda _: link(runner, lib, out, env), LINK_MEM)
    except Fail:
        if reuse:                    # a kept library may be damaged: the next Set up builds them again
            try:
                os.remove(os.path.join(lib, 'stamp.json'))
            except OSError:
                pass
        raise
    if zig_libs:
        zig_libs.seal(env['ZIG_GLOBAL_CACHE_DIR'], compiler)
    times['link'] = round(time.time() - t, 1)
    if not a.keep:
        progress('finish', 0, 1, 'Removing the build files')
        for d in ('lift', 'obj', 'zig-cache'):
            shutil.rmtree(out.at(d), ignore_errors=True)
    if out.prepared:
        write_json(out.at(OUTPUTS), written, durable=True)
    done = dict(stamp, exe_sha256=sha256(exe), seconds=times, finished=time.strftime('%Y-%m-%d %H:%M:%S'))
    if count:
        done['profile_mismatched'] = mismatched
    write_json(out.at('done.json'), done, durable=True)
    progress('finish', 1, 1, '%s is ready (%d s)' % (EXE, time.time() - t0))
    return 0


def build_with_options(a, out, cancel_file):
    """build() with the player's options. --optimize reuses this dump's profile (pkp_pgo.py) or makes one: the test version in
    build/pgo/gen, the session (here on a PC; Android: exit SESSION_EXIT, the app plays it and builds again), the merge. It needs
    a save to play a copy of (stops before building otherwise). A prepared build never plays the session: without a profile it is
    the normal build, which --check --optimize sends to Set up. Too many mismatches: Set up drops a kept profile and remakes it; one
    made in this run is kept (pkp_pgo.accept: it is of this code); a prepared build keeps it and check() then asks for Set up."""
    if not a.optimize:
        if os.path.isdir(os.path.join(out.game, 'build', 'pgo')):
            load_pgo().Store(out.game).clean_scratch()
        use_options(a.tune_cpu)
        return build(a, out, cancel_file)
    pgo = load_pgo()
    profdata, runtime = profile_tools(a.profdata)
    want = verify(a.exefs)
    k = pgo.key(want)
    store = pgo.Store(out.game)
    if not out.prepared and pgo.mismatched(out.at('done.json'), store, k):
        store.drop(k, 'the last build found too many functions that no longer match it')
    made_now = False
    while True:
        if not pgo.usable(store, k, profdata):
            if not store.session_done() and out.prepared:
                print('optimized build: no profile yet, the normal code is built (Set up makes the profile)', flush=True)
                use_options(a.tune_cpu)
                return build(a, out, cancel_file)
            why = pgo.off_track(store) if TARGET else None   # the app's play-test did not pass (no first house, never outdoors)
            if why:
                return no_house(a, out, cancel_file, pgo, store, why)
            if not store.session_done():
                try:
                    pgo.require_save(a.save_dir)
                except RuntimeError as e:
                    raise Fail('Optimized build: %s' % e)
                progress('profile', 0, 3, 'Optimized build: building the test version (step 1 of 3)')
                gen = Layout(out.game, folder=store.gen)
                use_options(a.tune_cpu, generate=store.raw_file(), runtime=runtime)
                rc = build(a, gen, cancel_file, cache=False)
                if rc:
                    return rc
                test = os.path.join(store.gen, EXE)
                if TARGET:              # Android: the app plays the session (pkp_pgo.session_env) and runs the build again
                    store.start_session(a.save_dir)
                    say('session', json.dumps(dict(pgo.session_env(store, headless=False), library=test)))
                    return pgo.SESSION_EXIT
                progress('profile', 1, 3, 'Optimized build: playing a short automatic session (step 2 of 3)')
                try:
                    pgo.run_session(Runner(cancel_file), test, out.game, a.save_dir, store)
                except RuntimeError as e:
                    if pgo.off_track(store):
                        return no_house(a, out, cancel_file, pgo, store, pgo.off_track(store))
                    raise Fail('Optimized build: %s' % e)
            progress('profile', 2, 3, 'Optimized build: building with the profile (step 3 of 3)')
            try:
                pgo.merge(store, k, profdata)
            except RuntimeError as e:
                shutil.rmtree(store.raw, ignore_errors=True)
                raise Fail('Optimized build: %s' % e)
            made_now = True
        store.clean_scratch()
        prof, order = store.profile(k), store.order(k)
        use_options(a.tune_cpu, True, prof, order if os.path.isfile(order) and os.path.getsize(order) else None,
                    profile_hash=pgo.profile_hash(prof))
        rc = build(a, out, cancel_file, count=pgo.count_mismatches)
        if rc or out.prepared or not pgo.mismatched(out.at('done.json'), store, k):
            return rc
        if made_now:
            pgo.accept(store, k, out.at('done.json'))
            print('optimized build: the new profile has many mismatches, it is kept (it is of this code)', flush=True)
            return rc
        store.drop(k, 'this build found too many functions that no longer match it')


def no_house(a, out, cancel_file, pgo, store, why):
    """The play-test did not pass (`why`: no first house yet, or it never got where its tour starts): the normal game is built and
    the player is told (pkp_pgo.wait_after_play_test: the launcher and the app read it)."""
    pgo.wait_after_play_test(store, why)
    progress('profile', 3, 3, pgo.MESSAGES[why])
    use_options(a.tune_cpu)
    return build(a, out, cancel_file)


def asked_options(a):
    return {'tune_cpu': bool(a.tune_cpu), 'optimize': bool(a.optimize)}


def set_up(a, game, cancel_file):
    """The normal build (Set up). A finished build/next/ made with these tools (an update that prepared it, then stopped
    before adopting it) is put in place instead of building again; another one (another release's, or unfinished) goes, its
    objects are in the cache. build/prev/ is only kept while the launcher's update runs."""
    if finish_adoption(game) and check(Layout(game), asked_options(a))[0]:
        return 0
    shutil.rmtree(os.path.join(game, 'build', PREV), ignore_errors=True)
    nxt = Layout(game, prepared=True)
    if os.path.isdir(nxt.work):
        if check(nxt, asked_options(a))[0]:
            adopt(game)
            shutil.rmtree(os.path.join(game, 'build', PREV), ignore_errors=True)
            return 0
        shutil.rmtree(nxt.work)
    return build_with_options(a, Layout(game), cancel_file)


def prepare(a, game, cancel_file):
    """--prepare: the build an update needs, made in build/next/ with this package's tools while the installed one stays as it
    is and playable (the launcher runs the downloaded release's copy of this script). Seconds when build/next/ is already
    current, or when the installed build already matches these tools (nothing to prepare)."""
    finish_adoption(game)
    shutil.rmtree(os.path.join(game, 'build', PREV), ignore_errors=True)
    out = Layout(game, prepared=True)
    if check(out, asked_options(a))[0]:
        progress('finish', 1, 1, 'The prepared %s matches this release' % EXE)
        return 0
    if check(Layout(game), asked_options(a))[0]:
        shutil.rmtree(out.work, ignore_errors=True)
        progress('finish', 1, 1, '%s already matches this release' % EXE)
        return 0
    for f in ('done.json', OUTPUTS):         # a stopped prepare must never read as finished
        if os.path.lexists(out.at(f)):
            os.remove(out.at(f))
    seed_lib(out)
    return build_with_options(a, out, cancel_file)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--exefs')
    ap.add_argument('--game')
    ap.add_argument('--jobs', type=int, default=max(1, (os.cpu_count() or 2) - 1))
    ap.add_argument('--cache-mb', type=int, default=CACHE_MB, help='size cap of the compiled-object cache in MiB (0 = off)')
    ap.add_argument('--keep', action='store_true', help='keep the generated sources and objects')
    ap.add_argument('--check', action='store_true', help='only say whether <game>/build/done.json matches these tools')
    ap.add_argument('--next', action='store_true', help='with --check: ask about the prepared build in <game>/build/next')
    ap.add_argument('--prepare', action='store_true', help='build into <game>/build/next, leaving the installed build alone')
    ap.add_argument('--adopt', action='store_true', help='move a finished <game>/build/next into place')
    ap.add_argument('--revert', action='store_true', help='put back the build the last --adopt replaced')
    ap.add_argument('--mem-per-job-mb', type=int, help='memory a compile job is given (default: by its source; with --target 1024)')
    ap.add_argument('--target', choices=TARGETS, help='build for this target instead of the host (default: the host)')
    ap.add_argument('--ndk', default=os.environ.get('ANDROID_NDK_HOME'), help='with --target android-arm64: the NDK')
    ap.add_argument('--cxx', help='with --target: the clang++ to use (instead of the NDK\'s)')
    ap.add_argument('--ar', help='with --target: the llvm-ar to use (instead of the NDK\'s)')
    ap.add_argument('--sysroot', help='with --target: the Android sysroot to give clang++')
    ap.add_argument('--optimize', action='store_true', help='optimized build: profile-guided, made and kept in <game>/build/pgo')
    ap.add_argument('--tune-cpu', action='store_true', help='build for this processor only (-mcpu of this machine)')
    ap.add_argument('--save-dir', help='with --optimize: the save the play-test session plays a copy of')
    ap.add_argument('--profdata', help='with --optimize: the llvm-profdata to use (instead of the package\'s pgo/tools)')
    ap.add_argument('--lift-one', help=argparse.SUPPRESS)
    a = ap.parse_args()
    if a.lift_one:                       # child process: one lifter run (keeps the lifter's own pool out of this process)
        from nxrecomp.__main__ import main as nx_main
        return nx_main(json.loads(a.lift_one)) or 0
    if a.target:
        try:
            use_target(a.target, a.ndk, a.cxx, a.ar, a.sysroot)
        except Fail as e:
            ap.error(str(e))
    if not a.game:
        ap.error('--game is required')
    game = os.path.abspath(a.game)
    global ASKED_EXEFS
    ASKED_EXEFS = a.exefs or None
    if a.check:
        try:
            current, reason, relink = check(Layout(game, prepared=a.next), asked_options(a))
        except (OSError, Fail) as e:         # a tool file that cannot be read: Set up then runs and names it
            current, reason, relink = False, 'cannot read the build tools: %s' % e, False
        print(json.dumps({'current': current, 'reason': reason, 'relink': relink}), flush=True)
        return 0 if current else 4 if relink else 3
    if a.adopt:
        return exclusive(game, lambda _: adopt(game))
    if a.revert:
        return exclusive(game, lambda _: revert(game))
    if not a.exefs:
        ap.error('--exefs is required')
    # The lifter runs as a child process in another directory, so a relative --exefs would not resolve there (it failed with
    # FileNotFoundError in nxrecomp, after the game files had been verified).
    a.exefs = os.path.abspath(a.exefs)
    return exclusive(game, lambda cancel_file: (prepare if a.prepare else set_up)(a, game, cancel_file))


if __name__ == '__main__':
    sys.exit(main())
