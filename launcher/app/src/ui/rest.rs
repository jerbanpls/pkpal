// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
//! The shaders left after the game can be played: translated by themselves while the window is open and nothing else runs. Not a page.

use super::Cx;
use crate::build::{setup, shaders};
use crate::jobs::{Loader, Outcome};

/// The job that gives way: `Cx::start_job` pauses it for any other, the game among them.
pub(super) const JOB: &str = "setup.rest_job";
/// The Set up page's job.
pub(super) const SET_UP: &str = "setup.job";

#[derive(Default)]
pub(super) struct Rest {
    /// Whether something is left; asked at the start and after each job.
    left: Option<Loader<bool>>,
    /// The player stopped it, or it failed: not again before Set up or the next start of the window.
    held: bool,
}

impl Rest {
    pub fn look(&mut self, cx: &Cx) {
        if self.held {
            return;
        }
        let (dir, cfg) = (cx.game_dir.clone(), cx.cfg.clone());
        // the marker first: the stage takes seconds, and most players have all their shaders
        let left = move || shaders::playable(&dir) && matches!(setup::stage(&dir, &cfg), Ok(setup::Stage::Playable));
        self.left = Some(Loader::start(cx.wake(), left));
    }

    pub fn job_ended(&mut self, cx: &Cx, title: &str, outcome: &Outcome) {
        match title {
            JOB => self.held = !matches!(outcome, Outcome::Done(_)),
            SET_UP => self.held = false,
            _ => (),
        }
        self.look(cx);
    }

    pub fn begin(&mut self, cx: &mut Cx) {
        if cx.job.is_some() || cx.game.is_some() {
            return;
        }
        let Some(left) = self.left.as_ref().and_then(Loader::get) else { return };
        self.left = None;
        if left {
            let (dir, cfg) = (cx.game_dir.clone(), cx.cfg.clone());
            let notice = cx.notice.take(); // that the game can be played stays to be read
            cx.start_job(JOB, move |job| setup::rest(job, &dir, &cfg));
            cx.notice = notice;
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::{config::Config, ui::Input};
    use eframe::egui;
    use std::time::Duration;

    fn ended(cx: &mut Cx) -> Option<(&'static str, Outcome)> {
        while !cx.job.as_ref().unwrap().1.finished() {
            std::thread::sleep(Duration::from_millis(5));
        }
        cx.take_ended()
    }

    #[test]
    fn the_rest_gives_way_to_every_other_job() {
        let mut cx = Cx::new(&egui::Context::default(), Config::default(), None, Input::Mouse);
        cx.start_job(JOB, |job| loop {
            job.check()?;
            std::thread::sleep(Duration::from_millis(5));
        });
        assert!(cx.job.is_some() && !cx.busy(), "nothing is switched off for it");
        cx.start_job("play.starting", |_| Ok("started".into()));
        assert!(cx.busy());
        assert!(ended(&mut cx).is_none(), "nobody is told of a pause that nobody asked for");
        assert_eq!(cx.job.as_ref().unwrap().0, "play.starting");
        assert!(matches!(ended(&mut cx), Some(("play.starting", Outcome::Done(text))) if text == "started"));
        assert!(cx.job.is_none() && !cx.busy());
    }

    #[test]
    fn a_player_who_stops_it_is_not_asked_again() {
        let cx = Cx::new(&egui::Context::default(), Config::default(), None, Input::Mouse);
        let mut rest = Rest::default();
        rest.job_ended(&cx, JOB, &Outcome::Paused);
        assert!(rest.held && rest.left.is_none());
        rest.job_ended(&cx, "play.after", &Outcome::Done(String::new()));
        assert!(rest.left.is_none());
        rest.job_ended(&cx, SET_UP, &Outcome::Done(String::new()));
        assert!(!rest.held && rest.left.is_some());
    }
}
