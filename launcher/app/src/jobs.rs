// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
//! Long work: Set up, an import, an update. It runs on its own thread and tells what it does; the window and the command line only look
//! on. One `Job` is one piece of work; clones are the same one.
//!
//! The rules for the work: `phase` at each step (with the share of the whole it takes), `progress` as often as wanted, `log` for lines
//! of tools, and `check()?` or `stopping()` at least once a second. Pause and Cancel both end it; `Stop::Cancel` also asks it to
//! take back what it began, Pause keeps everything finished so that a later start goes on from there.

use crate::{i18n, log, Error, Result};
use std::ops::Range;
use std::panic::{catch_unwind, AssertUnwindSafe};
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::{Arc, Mutex, MutexGuard, PoisonError};

const LINES_KEPT: usize = 200;

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Stop {
    Pause,
    Cancel,
}

#[derive(Clone, Debug, PartialEq)]
pub enum Outcome {
    /// With a sentence for the player.
    Done(String),
    Paused,
    Cancelled,
    Failed(Error),
}

/// What the player can see of a job.
#[derive(Clone, Debug, Default)]
pub struct State {
    pub title: String,
    pub step: String,
    /// 0..=1 of the whole job; never goes back.
    pub overall: f32,
    /// Of the present step, in whatever it counts; total 0: not known.
    pub done: u64,
    pub total: u64,
    /// A file's name or the like, small under the bar.
    pub detail: String,
    /// The last lines of the tools.
    pub lines: Vec<String>,
    /// None while it runs.
    pub outcome: Option<Outcome>,
    /// What the present step takes of the whole.
    pub(crate) share: Range<f32>,
}

/// Called after each change, on the job's thread: the window asks for a new picture, the command line prints.
pub type Watch = Arc<dyn Fn(&State) + Send + Sync>;

#[derive(Default)]
struct Flags {
    stop: AtomicBool,
    cancel: AtomicBool,
}

#[derive(Clone)]
pub struct Job {
    state: Arc<Mutex<State>>,
    flags: Arc<Flags>,
    watch: Watch,
}

impl Job {
    fn new(title: &'static str, watch: Watch) -> Job {
        log::line("job", &format!("{}: started", i18n::english(title)));
        let state = State { title: i18n::t(title).into(), ..State::default() };
        Job { state: Arc::new(Mutex::new(state)), flags: Arc::default(), watch }
    }

    /// Runs `work` on a thread of its own; its text or error becomes the outcome. `title`: a key.
    pub fn start(title: &'static str, watch: Watch, work: impl FnOnce(&Job) -> Result<String> + Send + 'static) -> Job {
        let job = Job::new(title, watch);
        let this = job.clone();
        std::thread::spawn(move || this.run(work));
        job
    }

    /// The same on the calling thread, for the command line and tests. `ready` gets the job before the work begins, to be able to stop it.
    pub fn here(title: &'static str, watch: Watch, ready: impl FnOnce(&Job), work: impl FnOnce(&Job) -> Result<String>) -> Outcome {
        let job = Job::new(title, watch);
        ready(&job);
        job.run(work)
    }

    fn run(&self, work: impl FnOnce(&Job) -> Result<String>) -> Outcome {
        // a panic would otherwise leave a job that never ends; the panic's own words went to stderr
        let result = catch_unwind(AssertUnwindSafe(|| work(self))).unwrap_or_else(|_| Err(Error::new("error.internal").detail("panic")));
        let outcome = match result {
            Ok(text) => Outcome::Done(text),
            Err(e) if e.is_stopped() && self.flags.cancel.load(Ordering::SeqCst) => Outcome::Cancelled,
            Err(e) if e.is_stopped() => Outcome::Paused,
            Err(e) => Outcome::Failed(e),
        };
        log::line("job", &match &outcome {
            Outcome::Failed(e) => format!("failed: {}", e.log_line()),
            Outcome::Done(_) => "done".into(),
            other => format!("{other:?}"),
        });
        self.change(|s| {
            if matches!(outcome, Outcome::Done(_)) {
                s.overall = 1.0;
            }
            s.outcome = Some(outcome.clone());
        });
        outcome
    }

    fn lock(&self) -> MutexGuard<'_, State> {
        self.state.lock().unwrap_or_else(PoisonError::into_inner)
    }

    fn change(&self, change: impl FnOnce(&mut State)) {
        let mut state = self.lock();
        change(&mut state);
        let seen = state.clone();
        drop(state); // the watcher may look at the job
        (self.watch)(&seen);
    }

    /// A new step. `text`: for the player, already in their language. `share`: what it takes of the whole job, `0.1..0.4`.
    pub fn phase(&self, text: impl Into<String>, share: Range<f32>) {
        let text = text.into();
        log::line("job", &text);
        self.change(|s| {
            s.overall = s.overall.max(share.start);
            (s.step, s.share, s.done, s.total) = (text, share, 0, 0);
            s.detail.clear();
        });
    }

    pub fn progress(&self, done: u64, total: u64, detail: &str) {
        self.change(|s| {
            (s.done, s.total) = (done, total);
            s.detail = detail.into();
            if total > 0 {
                let part = (done.min(total) as f64 / total as f64) as f32;
                s.overall = s.overall.max(s.share.start + (s.share.end - s.share.start) * part);
            }
        });
    }

    /// Another text for the present step, which goes on from where it is: why it waits. Returns the text it had.
    pub fn reword(&self, text: String) -> String {
        let mut before = String::new();
        self.change(|s| before = std::mem::replace(&mut s.step, text));
        before
    }

    /// A line of a tool or a fact worth keeping; English, also in the launcher's log.
    pub fn log(&self, line: &str) {
        log::line("job", line);
        self.change(|s| {
            if s.lines.len() == LINES_KEPT {
                s.lines.remove(0);
            }
            s.lines.push(line.into());
        });
    }

    pub fn stop(&self, how: Stop) {
        self.flags.cancel.store(how == Stop::Cancel, Ordering::SeqCst);
        self.flags.stop.store(true, Ordering::SeqCst);
    }

    pub fn stopping(&self) -> bool {
        self.flags.stop.load(Ordering::SeqCst)
    }

    /// The player pressed Cancel, not Pause: the work takes back what it began.
    pub fn cancelling(&self) -> bool {
        self.stopping() && self.flags.cancel.load(Ordering::SeqCst)
    }

    /// `job.check()?` ends the work when the player asked for it.
    pub fn check(&self) -> Result<()> {
        if self.stopping() { Err(Error::stopped()) } else { Ok(()) }
    }

    /// For carried code that takes a flag.
    pub fn stop_flag(&self) -> &AtomicBool {
        &self.flags.stop
    }

    pub fn snapshot(&self) -> State {
        self.lock().clone()
    }

    pub fn finished(&self) -> bool {
        self.lock().outcome.is_some()
    }
}

/// A value read in the background, for a page that must not wait for a disk: `let list = Loader::start(wake, backups)`, then `get()`
/// on each frame. No title, no Pause; anything the player should see or stop is a `Job`.
pub struct Loader<T>(Arc<Mutex<Option<T>>>);

impl<T: Clone + Send + 'static> Loader<T> {
    /// `wake`: called once the value is there.
    pub fn start(wake: impl FnOnce() + Send + 'static, read: impl FnOnce() -> T + Send + 'static) -> Loader<T> {
        Loader::start_with(None, wake, read)
    }

    /// Reads again what a page shows. The value of before stays until the new one is there: without it the page is shorter for a moment
    /// and jumps under the pointer.
    pub fn again(before: &mut Option<Loader<T>>, wake: impl FnOnce() + Send + 'static, read: impl FnOnce() -> T + Send + 'static) {
        *before = Some(Loader::start_with(before.as_ref().and_then(Loader::get), wake, read));
    }

    fn start_with(before: Option<T>, wake: impl FnOnce() + Send + 'static, read: impl FnOnce() -> T + Send + 'static) -> Loader<T> {
        let slot = Arc::new(Mutex::new(before));
        let theirs = slot.clone();
        std::thread::spawn(move || {
            let value = read();
            *theirs.lock().unwrap_or_else(PoisonError::into_inner) = Some(value);
            wake();
        });
        Loader(slot)
    }

    pub fn get(&self) -> Option<T> {
        self.0.lock().unwrap_or_else(PoisonError::into_inner).clone()
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn what_was_read_stays_until_the_new_is_there() {
        let (go, wait) = std::sync::mpsc::channel::<()>();
        let (woke, awake) = std::sync::mpsc::channel::<()>();
        let mut slot = Some(Loader(Arc::new(Mutex::new(Some(1)))));
        Loader::again(&mut slot, move || woke.send(()).unwrap(), move || {
            wait.recv().unwrap();
            2
        });
        assert_eq!(slot.as_ref().unwrap().get(), Some(1));
        go.send(()).unwrap();
        awake.recv().unwrap();
        assert_eq!(slot.unwrap().get(), Some(2));
    }

    fn run(work: impl FnOnce(&Job) -> Result<String>) -> (Outcome, Vec<f32>) {
        let seen = Arc::new(Mutex::new(Vec::new()));
        let theirs = seen.clone();
        let outcome = Job::here("tab.setup", Arc::new(move |s: &State| theirs.lock().unwrap().push(s.overall)), |_| (), work);
        let seen = seen.lock().unwrap().clone();
        (outcome, seen)
    }

    #[test]
    fn the_whole_never_goes_back() {
        let (outcome, seen) = run(|job| {
            job.phase("a", 0.0..0.5);
            job.progress(1, 2, "");
            job.progress(1, 4, "");
            job.phase("b", 0.5..1.0);
            job.progress(1, 2, "");
            Ok("fine".into())
        });
        assert_eq!(outcome, Outcome::Done("fine".into()));
        assert_eq!(seen, [0.0, 0.25, 0.25, 0.5, 0.75, 1.0]);
    }

    #[test]
    fn pause_cancel_and_a_panic_end_differently() {
        let stop = |how| run(move |job| {
            job.stop(how);
            job.check()?;
            unreachable!()
        }).0;
        assert_eq!(stop(Stop::Pause), Outcome::Paused);
        assert_eq!(stop(Stop::Cancel), Outcome::Cancelled);
        assert!(matches!(run(|_| panic!("on purpose")).0, Outcome::Failed(_)));
    }

    #[test]
    fn a_loader_hands_over_its_value() {
        let (sender, there) = std::sync::mpsc::channel();
        let loader = Loader::start(move || sender.send(()).unwrap(), || 7);
        there.recv().unwrap();
        assert_eq!(loader.get(), Some(7));
    }
}
