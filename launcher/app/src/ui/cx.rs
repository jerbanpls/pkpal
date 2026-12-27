// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
//! What the pages share: the settings, the game folder, the one running job, the game, and messages to the player.

use crate::config::{self, Config};
use crate::jobs::{Job, Outcome, Stop};
use crate::play::start::Running;
use super::{icons::Icons, rest};
use crate::ui::Tab;
use crate::{i18n, log, paths, Error, Result};
use eframe::egui;
use std::path::PathBuf;
use std::sync::Arc;

/// What the player used last; it decides the size of everything and whether the pad's hints show.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Input {
    Mouse,
    Pad,
}

/// One line above the page until the player closes it or the next one comes.
#[derive(Clone, Debug, PartialEq)]
pub struct Notice {
    pub bad: bool,
    pub text: String,
}

type Work = Box<dyn FnOnce(&Job) -> Result<String> + Send>;

pub struct Cx {
    pub ctx: egui::Context,
    pub cfg: Config,
    /// None: never written (examples/picture.rs).
    settings_file: Option<PathBuf>,
    pub game_dir: PathBuf,
    pub input: Input,
    /// The game while it runs, for `play::start::start`.
    pub game: Option<Running>,
    pub(super) job: Option<(&'static str, Job)>,
    /// What waits until the shaders' job has paused (ui/rest.rs).
    waiting: Option<(&'static str, Work)>,
    pub(super) notice: Option<Notice>,
    pub(super) go: Option<Tab>,
    pub(super) icons: Icons,
}

impl Cx {
    pub(super) fn new(ctx: &egui::Context, cfg: Config, settings_file: Option<PathBuf>, input: Input) -> Cx {
        let game_dir = paths::game_dir(&cfg);
        let icons = Icons::new(cfg.icon);
        Cx { ctx: ctx.clone(), cfg, settings_file, game_dir, input, game: None, job: None, waiting: None, notice: None, go: None, icons }
    }

    /// `cx.change(|cfg| cfg.gentle_build = true)`: changes the settings and writes them, over what a job has written meanwhile. A
    /// failure is told, and the change counts until the settings are read again.
    pub fn change(&mut self, change: impl FnOnce(&mut Config)) {
        let window = self.cfg.window; // only the window knows it, and it is not written at each move
        let change = |cfg: &mut Config| {
            cfg.window = window;
            change(cfg);
        };
        let Some(file) = &self.settings_file else {
            let mut cfg = self.cfg.clone();
            change(&mut cfg);
            return self.use_settings(cfg);
        };
        let (cfg, saved) = config::update(file, &self.cfg, change);
        self.use_settings(cfg);
        self.ok(saved);
    }

    pub(super) fn keeps_settings(&self) -> bool {
        self.settings_file.is_some()
    }

    /// Settings a job may have written meanwhile (Set up keeps `dump_dir`).
    pub(super) fn read_settings_again(&mut self) {
        if let Some(cfg) = self.settings_file.as_ref().and_then(|file| config::written(file)) {
            self.use_settings(Config { window: self.cfg.window, ..cfg });
        }
    }

    fn use_settings(&mut self, cfg: Config) {
        self.game_dir = paths::game_dir(&cfg);
        self.cfg = cfg;
    }

    /// Draws the window again from any thread, for `jobs::Loader` and the end of the game.
    pub fn wake(&self) -> impl Fn() + Send + Sync + 'static {
        let ctx = self.ctx.clone();
        move || ctx.request_repaint()
    }

    /// A job runs: buttons that would start another one, or change what it works on, are switched off. The shaders' job gives way and
    /// does not count.
    pub fn busy(&self) -> bool {
        self.waiting.is_some() || self.job.as_ref().is_some_and(|(title, _)| *title != rest::JOB)
    }

    /// Starts the one job the window shows; its card has Pause and Cancel. Told, and nothing started, while another one runs.
    pub fn start_job(&mut self, title: &'static str, work: impl FnOnce(&Job) -> Result<String> + Send + 'static) {
        if self.busy() {
            return self.fail(&Error::new("error.busy"));
        }
        self.notice = None;
        if let Some((_, job)) = &self.job {
            job.stop(Stop::Pause);
            self.waiting = Some((title, Box::new(work)));
            return;
        }
        let wake = self.wake();
        self.job = Some((title, Job::start(title, Arc::new(move |_| wake()), work)));
    }

    /// The job that has ended. One that gave way is not told: what waited for it starts.
    pub(super) fn take_ended(&mut self) -> Option<(&'static str, Outcome)> {
        let (title, job) = self.job.take_if(|(_, job)| job.finished())?;
        if let Some((next, work)) = self.waiting.take() {
            self.start_job(next, work);
            return None;
        }
        job.snapshot().outcome.map(|outcome| (title, outcome))
    }

    pub fn say(&mut self, text: impl Into<String>) {
        self.notice = Some(Notice { bad: false, text: text.into() }).filter(|n| !n.text.is_empty());
    }

    /// Tells the player and the log.
    pub fn fail(&mut self, e: &Error) {
        log::line("window", &e.log_line());
        self.notice = Some(Notice { bad: true, text: e.text() });
    }

    /// `if let Some(list) = cx.ok(players::list::load(dir))`: the value, or the error told.
    pub fn ok<T>(&mut self, result: Result<T>) -> Option<T> {
        result.inspect_err(|e| self.fail(e)).ok()
    }

    /// To another page, after this frame.
    pub fn go(&mut self, tab: Tab) {
        self.go = Some(tab);
    }

    pub(super) fn tell_outcome(&mut self, outcome: &Outcome) {
        match outcome {
            Outcome::Done(text) => self.say(text.as_str()),
            Outcome::Paused => self.say(i18n::t("job.paused")),
            Outcome::Cancelled => self.say(i18n::t("job.cancelled")),
            Outcome::Failed(e) => self.notice = Some(Notice { bad: true, text: e.text() }), // jobs.rs has logged it
        }
    }
}
