// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
//! Keeps the PC usable while Set up works on it. It leaves processor threads and memory to everything else, looks at the free memory
//! once a second, and rather waits, or ends a tool and starts it again with fewer jobs, than let the PC run full. This one is for
//! tools that are one program with a number of jobs, the shader tools; pkp_build.py also runs without the launcher and has its own
//! for the compilers it starts (pkp_guard.py), with the same rules.
//!
//! ```text
//! loop {
//!     let start = guard.start(need)?;                              // waits for room; says how many jobs have it
//!     let ended = run.guarded(Some(&mut guard), command, line)?;   // ends the tool when memory gets short
//!     if !ended.short { break }
//!     guard.stopped()?;                                            // fewer jobs from now on; keep what is finished
//! }
//! ```

use crate::jobs::Job;
use crate::platform::this_pc::{self, Memory};
use crate::{i18n, Error, Result};
use std::path::{Path, PathBuf};
use std::time::{Duration, Instant};

const MB: u64 = 1 << 20;
const GB: u64 = 1 << 30;
/// Left to other programs: a quarter of the memory, and at least this. Below it nothing new starts, below half of it a tool is ended.
const LEAST_ROOM: u64 = 2 * GB;
/// Left free on the game's drive.
const DRIVE_ROOM: u64 = GB;
/// Less than this above half the room is not worth a start.
const FIRST_TRY: u64 = 128 * MB;
const LOOK_EVERY: Duration = Duration::from_secs(1);
/// Enough was free for so long: one more job from now on.
const QUIET: Duration = Duration::from_secs(2 * 60);
/// A tool that had to be ended with one job, because it needs more than there is, starts again after this, then after twice that ...
const TRY_AGAIN: Duration = Duration::from_secs(60);
/// ... or as soon as this much more is free than at its last start.
const MORE: u64 = 256 * MB;
/// Without getting on for so long, Set up stops.
const WAIT_AT_MOST: Duration = Duration::from_secs(30 * 60);

/// Jobs at once on so many threads: all but one of up to four, else all but two.
pub(super) fn jobs_on(cpus: usize) -> usize {
    if cpus <= 4 { cpus.saturating_sub(1).max(1) } else { cpus - 2 }
}

/// Set up waited long enough for memory. Also the end of pkp_build.py's guard, which waits as long.
pub(super) fn no_memory() -> Error {
    Error::new("build.no_memory").with("minutes", WAIT_AT_MOST.as_secs() / 60)
}

/// What a tool takes, in bytes: `kept` however many jobs it has, and `per_job`.
#[derive(Clone, Copy)]
pub(super) struct Need {
    pub kept: u64,
    pub per_job: u64,
}

pub(super) struct Start {
    pub jobs: usize,
    /// Above the room for other programs; 0: not known.
    pub spare: u64,
}

/// What the guard sees of the PC, so that tests can make one up.
pub(super) trait Pc {
    fn memory(&self) -> Option<Memory>;
    fn drive(&self) -> Option<u64>;
    /// Since any moment in the past.
    fn now(&self) -> Duration;
    fn sleep(&self, time: Duration);
}

struct ThisPc {
    game_dir: PathBuf,
    memory: fn() -> Option<Memory>,
    begun: Instant,
}

impl Pc for ThisPc {
    fn memory(&self) -> Option<Memory> {
        (self.memory)()
    }

    fn drive(&self) -> Option<u64> {
        this_pc::free_space(&self.game_dir)
    }

    fn now(&self) -> Duration {
        self.begun.elapsed()
    }

    fn sleep(&self, time: Duration) {
        std::thread::sleep(time);
    }
}

/// The tool that runs now or ran last.
#[derive(Default)]
struct Turn {
    jobs: usize,
    need: u64,
    /// At its start.
    free: u64,
    /// Less than the room was free meanwhile.
    low: bool,
}

pub(super) struct Guard<'a> {
    job: &'a Job,
    pc: Box<dyn Pc + 'a>,
    /// Jobs at once, now and at most.
    jobs: usize,
    most: usize,
    turn: Turn,
    looked: Option<Duration>,
    /// Memory was last short, or one more job was let in.
    quiet_since: Duration,
    drive_full: bool,
    stops: u32,
    /// How often in a row a single job needed more than there was, and since when.
    stuck: u32,
    stuck_since: Option<Duration>,
    /// Until then nothing starts, but with `wanted` bytes free.
    not_before: Duration,
    wanted: u64,
}

fn size(bytes: u64) -> String {
    format!("{:.1} GB", bytes as f64 / GB as f64)
}

impl<'a> Guard<'a> {
    /// `jobs`: the most that may run at once.
    pub fn new(job: &'a Job, game_dir: &Path, jobs: usize) -> Guard<'a> {
        Guard::on(job, Box::new(ThisPc { game_dir: game_dir.into(), memory: this_pc::memory, begun: Instant::now() }), jobs)
    }

    /// For the game itself: it reserves about 11 GB at its start and uses a part of them.
    pub fn for_game(job: &'a Job, game_dir: &Path) -> Guard<'a> {
        Guard::on(job, Box::new(ThisPc { game_dir: game_dir.into(), memory: this_pc::memory_with_reserved, begun: Instant::now() }), 1)
    }

    fn on(job: &'a Job, pc: Box<dyn Pc + 'a>, jobs: usize) -> Guard<'a> {
        let (most, quiet_since) = (jobs.max(1), pc.now());
        Guard {
            job,
            pc,
            jobs: most,
            most,
            turn: Turn::default(),
            looked: None,
            quiet_since,
            drive_full: false,
            stops: 0,
            stuck: 0,
            stuck_since: None,
            not_before: Duration::ZERO,
            wanted: 0,
        }
    }

    fn log(&self, text: &str) {
        self.job.log(&format!("guard: {text}"));
    }

    fn room(memory: Memory) -> u64 {
        LEAST_ROOM.max(memory.total / 4)
    }

    /// For work that Set up can do without: more is free than what is left to other programs.
    pub fn has_room(&self) -> bool {
        self.pc.memory().is_none_or(|m| m.free > Guard::room(m))
    }

    /// Waits until at least one job has room, and says how many have. Err: Pause, the drive is full, or there was no room for too long.
    pub fn start(&mut self, need: Need) -> Result<Start> {
        // a tool that was too big counts for more at each try
        let grown = |bytes: u64| (0..self.stuck.min(8)).fold(bytes, |b, _| b / 2 * 3);
        let need = Need { kept: grown(need.kept), per_job: grown(need.per_job).max(1) };
        let begun = self.pc.now();
        self.drive_full = false;
        let mut step = None; // the step's own text, while it is replaced
        let start = loop {
            self.job.check()?;
            if self.pc.drive().is_some_and(|free| free < DRIVE_ROOM) {
                return Err(self.drive_error());
            }
            let Some(memory) = self.pc.memory() else {
                self.log(&format!("{} jobs; how much memory is free is not known", self.jobs));
                self.turn = Turn { jobs: self.jobs, ..Turn::default() };
                break Start { jobs: self.jobs, spare: 0 };
            };
            let (now, room) = (self.pc.now(), Guard::room(memory));
            let spare = memory.free.saturating_sub(room);
            let held = now < self.not_before && memory.free < self.wanted;
            let fits = spare.saturating_sub(need.kept) / need.per_job;
            // one job may try though its estimate does not fit, for estimates are high: it is ended if it takes too much
            if !held && (fits > 0 || memory.free >= room / 2 + FIRST_TRY) {
                let jobs = usize::try_from(fits).unwrap_or(usize::MAX).clamp(1, self.jobs);
                let (free, total, kept) = (size(memory.free), size(memory.total), size(room));
                self.log(&format!("{jobs} jobs of at most {}; {free} of {total} memory free, {kept} of it kept for other programs", self.jobs));
                self.turn = Turn { jobs, need: need.kept + need.per_job, free: memory.free, low: false };
                break Start { jobs, spare };
            }
            if step.is_none() {
                self.log(&format!("paused: only {} memory free", size(memory.free)));
                step = Some(self.job.reword(i18n::t("build.paused_memory").into()));
            } else if now.saturating_sub(begun) > WAIT_AT_MOST {
                return Err(no_memory());
            }
            self.pc.sleep(LOOK_EVERY);
        };
        if let Some(text) = step {
            self.log(&format!("goes on after a pause of {} s", self.pc.now().saturating_sub(begun).as_secs()));
            self.job.reword(text);
        }
        Ok(start)
    }

    /// Call it as often as wanted while the tool runs. True: end the tool, then ask `stopped`.
    pub fn watch(&mut self) -> bool {
        let now = self.pc.now();
        if self.looked.is_some_and(|at| now.saturating_sub(at) < LOOK_EVERY) {
            return false;
        }
        self.looked = Some(now);
        if self.pc.drive().is_some_and(|free| free < DRIVE_ROOM) {
            self.drive_full = true;
            self.log("the drive is nearly full: the tool is stopped");
            return true;
        }
        let Some(memory) = self.pc.memory() else { return false };
        let room = Guard::room(memory);
        if memory.free < room {
            (self.quiet_since, self.turn.low) = (now, true);
        } else if self.jobs < self.most && now.saturating_sub(self.quiet_since) >= QUIET {
            (self.quiet_since, self.jobs) = (now, self.jobs + 1);
            self.log(&format!("enough memory for {} s: up to {} jobs from the next start on", QUIET.as_secs(), self.jobs));
        }
        let short = memory.free < room / 2;
        if short {
            self.log(&format!("only {} memory free: the tool is stopped", size(memory.free)));
        }
        short
    }

    /// A failure of the tool that ran last may come from too little memory: several jobs shared it, or little was free.
    pub fn may_be_memory(&self) -> bool {
        self.turn.jobs > 1 || self.turn.low
    }

    /// Something was finished, so the wait for memory is not in vain.
    pub fn got_on(&mut self) {
        (self.stuck, self.stuck_since) = (0, None);
    }

    /// After the tool was ended for its memory, by `watch` or by the system. Fewer jobs from now on. One job that by its need had
    /// room lost it to another program and starts as soon as it fits; one that needs more than there is waits longer each time.
    pub fn stopped(&mut self) -> Result<()> {
        if self.drive_full {
            return Err(self.drive_error());
        }
        let now = self.pc.now();
        self.stops += 1;
        self.jobs = (self.turn.jobs / 2).clamp(1, self.jobs);
        self.quiet_since = now;
        self.log(&format!("memory ran short ({} times so far): the tool starts again, {} jobs at most for now", self.stops, self.jobs));
        let Turn { jobs, need, free, .. } = self.turn;
        let room = self.pc.memory().map_or(LEAST_ROOM, Guard::room);
        if jobs > 1 || free.saturating_sub(need) >= room / 2 {
            return Ok(());
        }
        if now.saturating_sub(*self.stuck_since.get_or_insert(now)) > WAIT_AT_MOST {
            return Err(no_memory());
        }
        let pause = TRY_AGAIN * 2u32.pow(self.stuck.min(8));
        self.stuck += 1;
        (self.not_before, self.wanted) = (now + pause, free + MORE);
        self.log(&format!("one job needs more memory than was free ({}): the next try in {} s, or with more free", size(free), pause.as_secs()));
        Ok(())
    }

    fn drive_error(&self) -> Error {
        Error::new("build.drive_full").detail(format!("{} free", size(self.pc.drive().unwrap_or(0))))
    }
}

#[cfg(test)]
#[path = "guard_tests.rs"]
mod tests;

#[cfg(test)]
#[path = "guarded_tests.rs"]
mod guarded_tests;
