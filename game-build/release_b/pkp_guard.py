# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 PKP2NX contributors
# Copyright (C) 2026 PKPal contributors
"""Keeps a PC usable while pkp_build.py works on it: the lifter, the compilers and the link run as turns of a Guard. It leaves processor
threads and memory to everything else, looks at the free memory once a second, and rather waits, or ends a tool and runs it again
later, than let the PC run full. pkp_build.py loads this file on a PC only; a phone's build has a budget of its own.

    guard = Guard(jobs, folder, check, give_up, tell, end)
    result = guard.steady(work, per_job, kept, workers)     # from any thread, as many as there are

work(n) starts its programs through Runner.run, which tells the guard about them (began, ended). It may use n workers and is called
again, with all it had begun thrown away, when the guard ended its program: Stopped goes up through it.

The launcher has the same rules for the shader tools (launcher/app/src/build/guard.rs)."""
import contextlib
import os
import shutil
import subprocess
import sys
import threading
import time

GIB = 1 << 30
MIB = 1 << 20
LEAST_ROOM = 2 * GIB      # left to other programs, or a quarter of the memory. Below it nothing new starts, below half of it one is ended
DRIVE_ROOM = 1 * GIB      # left free on the drive of the game folder
FIRST_TRY = 128 * MIB     # less than this above half the room is not worth a start
LOOK_EVERY = 1.0          # seconds
TRY_AGAIN = 60            # seconds until a tool that was ended though it ran alone starts again: this long, then twice, four times ...
MORE = 256 * MIB          # or as soon as this much more is free than at its last start
QUIET = 2 * 60            # seconds with enough free until one more runs at once again
WAIT_AT_MOST = 30 * 60    # seconds without getting on before the build gives up
KILLED = -9               # by the system, on Linux, when memory ran out


class Stopped(Exception):
    """The guard ended this program to free its memory: not its fault."""


# --- what the PC has -------------------------------------------------------------------------------------------------------------------

def _linux():
    values = {}
    with open('/proc/meminfo') as f:
        for line in f:
            name, _, rest = line.partition(':')
            if name in ('MemTotal', 'MemAvailable'):
                values[name] = 1024 * int(rest.split()[0])
    total, free = values['MemTotal'], values['MemAvailable']
    for limit, left in _groups():
        total, free = min(total, limit), min(free, left)
    return total, max(0, free)


def _groups():
    """(limit, what is left of it) of each control group with a limit that this runs in, as in a container (cgroup v2)."""
    root = '/sys/fs/cgroup'
    try:
        with open('/proc/self/cgroup') as f:
            own = [line[3:].strip() for line in f if line.startswith('0::')]
    except OSError:
        return
    folder = root + own[0].rstrip('/') if own else ''
    while folder.startswith(root):
        with contextlib.suppress(OSError, ValueError):       # "max", no limit, is a ValueError
            limit, used = (int(_read(folder, n)) for n in ('memory.max', 'memory.current'))
            files = sum(int(line.split()[1]) for line in _read(folder, 'memory.stat').splitlines()
                        if line.startswith(('inactive_file ', 'active_file ')))      # the system takes these back when asked
            yield limit, limit - max(0, used - files)
        folder = os.path.dirname(folder)


def _read(folder, name):
    with open(os.path.join(folder, name)) as f:
        return f.read()


def _windows():
    import ctypes
    from ctypes import wintypes

    class Status(ctypes.Structure):
        _fields_ = [('size', wintypes.DWORD), ('load', wintypes.DWORD)] + [
            (n, ctypes.c_uint64) for n in ('total', 'free', 'commit_total', 'commit_free', 'space', 'space_free', 'more')]

    status = Status(size=ctypes.sizeof(Status))
    if not ctypes.windll.kernel32.GlobalMemoryStatusEx(ctypes.byref(status)):
        raise OSError('GlobalMemoryStatusEx')
    return status.total, min(status.free, status.commit_free)     # programs also end when the page file cannot grow


def _mac():
    def ask(*cmd):
        return subprocess.run(cmd, capture_output=True, text=True, check=True, stdin=subprocess.DEVNULL).stdout

    pages, size = 0, 4096
    for line in ask('/usr/bin/vm_stat').splitlines():
        name, _, count = line.partition(':')
        if 'page size of' in line:
            size = int(line.split('page size of')[1].split()[0])
        elif name in ('Pages free', 'Pages inactive', 'Pages speculative', 'Pages purgeable'):
            pages += int(count.strip(' .'))
    return int(ask('/usr/sbin/sysctl', '-n', 'hw.memsize')), pages * size


def memory():
    """(all of the memory, what is free now) in bytes; None if not known."""
    try:
        return (_windows if os.name == 'nt' else _mac if sys.platform == 'darwin' else _linux)()
    except (OSError, ValueError, KeyError, AttributeError, IndexError, subprocess.SubprocessError):
        return None


def default_jobs(count=None):
    """Programs at once: all but one of up to four threads, else all but two."""
    if not count:
        try:
            count = len(os.sched_getaffinity(0))
        except (AttributeError, OSError):
            count = os.cpu_count() or 1
    return max(1, count - 1) if count <= 4 else count - 2


def _size(count):
    return '%.1f GB' % (count / GIB)


# --- the guard ------------------------------------------------------------------------------------------------------------------------

class _Turn:
    """One call of work()."""

    def __init__(self, number, need, workers, alone_free, low):
        self.number, self.need, self.workers = number, need, workers
        self.alone_free = alone_free     # memory at its start if it started alone, else None
        self.low = low                   # less than the room was free meanwhile
        self.program = None
        self.stopped = False


class Guard:
    """jobs: programs at once, at most. folder: on the drive that is written to. check(): raises when the player stopped the build.
    give_up(what, text): raises; what is 'memory' or 'drive'. tell(kind, text): a line for the launcher. end(program): ends it with all
    it started, and returns when they are gone. look: memory(), or a test's."""
    Stopped = Stopped

    def __init__(self, jobs, folder, check, give_up, tell, end, look=memory, clock=time.monotonic):
        self.jobs = self.most = max(1, min(jobs or default_jobs(), default_jobs()))
        self.folder, self.check, self.give_up, self.tell, self.end = folder, check, give_up, tell, end
        self.look, self.clock = look, clock
        self.lock = threading.Condition(threading.RLock())
        self.own = threading.local()
        self.turns = []
        self.count = self.stops = 0
        self.over = None         # what give_up() was told: the other threads end with it too
        self.budget = None       # for all turns together
        self.quiet_since = clock()       # memory was last short, or one more was let in
        self.full_since = None   # when the pause began
        self.stuck_since = None  # when one was first ended though it ran alone and nothing got finished since
        self.stuck = 0           # how often since
        self.not_before = self.too_large = self.wanted = 0       # until then nothing of that size starts, but with so much free
        self.looked = clock()
        self.seen, self.seen_at = look(), clock()
        if self.seen:
            total, free = self.seen
            self._log('%d jobs at most; %s of %s memory free, %s of it kept for other programs'
                      % (self.jobs, _size(free), _size(total), _size(self._room(total))))
        else:
            self._log('%d jobs at most; how much memory is free is not known' % self.jobs)

    @staticmethod
    def _room(total):
        return max(LEAST_ROOM, total // 4)

    @staticmethod
    def _log(text):
        print('guard: ' + text, flush=True)

    def _memory(self):
        """memory(), asked again when the last answer is half a second old."""
        now = self.clock()
        if now - self.seen_at >= LOOK_EVERY / 2:
            self.seen, self.seen_at = self.look(), now
        return self.seen

    def steady(self, work, per_job, kept=0, workers=1):
        """work(n), n of `workers` having room at per_job bytes each besides `kept`. Again when it was ended for its memory."""
        while True:
            turn = self._enter(per_job, kept, workers)
            self.own.turn = turn
            try:
                result = work(turn.workers)
                with self.lock:
                    self.stuck, self.stuck_since = 0, None
                return result
            except Stopped:
                with self.lock:
                    if self._fewer(turn):        # it was too big: it counts for more each time
                        per_job, kept = per_job * 3 // 2, kept * 3 // 2
            finally:
                self.own.turn = None
                with self.lock:
                    self.turns.remove(turn)
                    self.lock.notify_all()

    def may_be_memory(self):
        """A failure in this thread's turn may come from too little memory: little was free while it ran."""
        turn = getattr(self.own, 'turn', None)
        return bool(turn and turn.low)

    # Runner.run tells what this thread's turn runs

    def began(self, program):
        turn = getattr(self.own, 'turn', None)
        if turn:
            with self.lock:
                turn.program = program

    def ended(self, code):
        turn = getattr(self.own, 'turn', None)
        if turn:
            with self.lock:
                turn.program = None
            if code != 0 and (turn.stopped or (code == KILLED and os.name != 'nt')):
                raise Stopped()

    # waiting for room

    def _enter(self, per_job, kept, workers):
        while True:
            self.check()
            with self.lock:
                if self.over:
                    self.give_up(*self.over)
                n = self._fits(per_job, kept, workers)
                if n:
                    seen = self._memory()
                    self.count += 1
                    turn = _Turn(self.count, kept + n * per_job, n, None if self.turns else seen[1] if seen else 0,
                                 bool(seen and seen[1] < self._room(seen[0])))
                    self.turns.append(turn)
                    if workers > 1:
                        self._log('%d of %d workers have room' % (n, workers))
                    return turn
                self.lock.wait(LOOK_EVERY)

    def _fits(self, per_job, kept, workers):
        """How many workers may start now; 0: wait."""
        if len(self.turns) >= self.jobs:
            return 0
        free = shutil.disk_usage(self.folder).free
        if free < DRIVE_ROOM:
            if not self.turns:           # what runs may still finish
                self._end('drive', 'The drive is nearly full (%s free in %s). Free some space and press Set up again: it continues where it '
                          'stopped.' % (_size(free), self.folder))
            return 0
        workers = min(workers, self.jobs)
        seen = self._memory()
        if not seen:
            return workers
        room = self._room(seen[0])
        spare = seen[1] - room
        # What the turns together may be booked for: measured while nothing runs, or since then if more has become free. One that has
        # taken its share would otherwise count twice, as booked and as no longer free.
        self.budget = max(self.budget, spare) if self.turns else spare
        fits = min(self.budget - sum(t.need for t in self.turns), spare)
        held = self.clock() < self.not_before and seen[1] < self.wanted and kept + per_job >= self.too_large
        if not held and fits - kept >= per_job:
            self._goes_on()
            return min(workers, (fits - kept) // per_job)
        if self.turns:
            return 0
        # alone, one may try though its estimate does not fit, for estimates are high: watch() ends it if it takes too much
        if not held and seen[1] >= room // 2 + FIRST_TRY:
            self._goes_on()
            return 1
        now = self.clock()
        if self.full_since is None:
            self.full_since = now
            self._log('paused: only %s memory free. Close other programs' % _size(seen[1]))
            self.tell('paused', 'memory')
        elif now - self.full_since > WAIT_AT_MOST:
            self._no_memory()
        return 0

    def _goes_on(self):
        if self.full_since is not None:
            self._log('goes on after a pause of %d s' % (self.clock() - self.full_since))
            self.tell('resumed', 'memory')
            self.full_since = None

    def _no_memory(self):
        self._end('memory', 'This PC was short of memory for %d minutes. Close other programs and press Set up again: it continues where '
                  'it stopped.' % (WAIT_AT_MOST // 60))

    def _end(self, what, text):
        self.over = (what, text)
        self.lock.notify_all()
        self.give_up(what, text)

    # while they run

    def watch(self):
        """Called often, by the thread that watches the build. Ends the largest turn, the newest of these, when others are about to run
        short, and lets one more in when memory has been enough for a while."""
        with self.lock:
            now = self.clock()
            if not self.turns or now - self.looked < LOOK_EVERY:
                return
            self.looked = now
            seen = self._memory()
            if not seen:
                return
            room = self._room(seen[0])
            if seen[1] < room:
                self.quiet_since = now
                for turn in self.turns:
                    turn.low = True
            elif self.jobs < self.most and now - self.quiet_since >= QUIET:
                self.jobs, self.quiet_since = self.jobs + 1, now
                self._log('enough memory for %d s: up to %d at once again' % (QUIET, self.jobs))
                self.lock.notify_all()
            if seen[1] >= room // 2 or any(t.stopped for t in self.turns):
                return
            running = [t for t in self.turns if t.program is not None]
            if not running:
                return
            turn = max(running, key=lambda t: (t.need, t.number))
            turn.stopped, program = True, turn.program
            self._log('only %s memory free: one of %d tools is stopped' % (_size(seen[1]), len(self.turns)))
        self.end(program)

    def _fewer(self, turn):
        """After a turn was ended: fewer at once for now. Returns whether it was too big: it ran alone and by its need had no room, so it
        waits for more memory. Had it room, another program took that, and it starts again when it fits."""
        self.stops += 1
        ran = max(len(self.turns), turn.workers)
        self.jobs = max(1, min(self.jobs, ran // 2))
        self.quiet_since = now = self.clock()
        self._log('memory ran short (%d times so far): it runs again later, %d at once for now' % (self.stops, self.jobs))
        seen = self._memory()
        if ran > 1 or turn.alone_free is None or turn.alone_free - turn.need >= self._room(seen[0] if seen else 0) // 2:
            return False
        if self.stuck_since is None:
            self.stuck_since = now
        elif now - self.stuck_since > WAIT_AT_MOST:
            self._no_memory()
        pause = TRY_AGAIN * 2 ** self.stuck
        self.stuck += 1
        self.not_before, self.too_large, self.wanted = now + pause, turn.need, turn.alone_free + MORE
        self._log('one tool alone needs more memory than was free (%s): the next try in %d s, or with more free'
                  % (_size(turn.alone_free), pause))
        return True
