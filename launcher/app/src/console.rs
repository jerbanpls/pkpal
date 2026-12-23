// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
//! A job seen from a terminal: lines `progress <0..1> <text>`, the format RecompLauncher reads (docs/command-line.md).

use crate::jobs::{Job, Outcome, State, Stop, Watch};
use crate::{i18n, platform, Result};
use std::io::Write;
use std::sync::{Arc, Mutex, PoisonError};
use std::time::{Duration, Instant};

/// RecompLauncher gives up on a step that prints nothing for an hour, and a compiler can be quiet for long.
const SAY_AGAIN: Duration = Duration::from_secs(3 * 60);
const LOOK: Duration = Duration::from_millis(200);

struct Line {
    percent: u32,
    text: String,
    at: Instant,
}

impl Line {
    fn print(&mut self) {
        // a closed pipe is no reason to stop a build
        let _ = writeln!(std::io::stdout(), "progress {:.2} {}", f64::from(self.percent) / 100.0, self.text);
        self.at = Instant::now();
    }
}

/// The text of a message on one line: a progress line ends at its newline.
pub fn one_line(text: &str) -> String {
    text.split_whitespace().collect::<Vec<_>>().join(" ")
}

/// What to print next, if the state says something new. 1.00 is kept for the end.
fn news(line: &Line, state: &State) -> Option<(u32, String)> {
    let percent = ((state.overall * 100.0) as u32).min(99);
    let text = one_line(if state.step.is_empty() { &state.title } else { &state.step });
    (state.outcome.is_none() && (percent, &text) != (line.percent, &line.text)).then_some((percent, text))
}

/// Runs a job in the terminal and returns the exit code: 0 done, 1 not. Ctrl+C pauses it.
pub fn run(title: &'static str, work: impl FnOnce(&Job) -> Result<String>) -> i32 {
    platform::catch_interrupt();
    let line = Arc::new(Mutex::new(Line { percent: 0, text: i18n::t(title).into(), at: Instant::now() }));
    line.lock().unwrap_or_else(PoisonError::into_inner).print();
    let theirs = line.clone();
    let watch: Watch = Arc::new(move |state| {
        let mut line = theirs.lock().unwrap_or_else(PoisonError::into_inner);
        if let Some((percent, text)) = news(&line, state) {
            (line.percent, line.text) = (percent, text);
            line.print();
        }
    });
    let look_on = |job: &Job| {
        let job = job.clone();
        std::thread::spawn(move || {
            while !job.finished() {
                if platform::interrupted() {
                    job.stop(Stop::Pause);
                }
                let mut line = line.lock().unwrap_or_else(PoisonError::into_inner);
                if line.at.elapsed() >= SAY_AGAIN {
                    line.print();
                }
                drop(line);
                std::thread::sleep(LOOK);
            }
        });
    };
    match Job::here(title, watch, look_on, work) {
        Outcome::Done(text) => {
            println!("progress 1.00 {}", one_line(&text));
            0
        }
        Outcome::Paused | Outcome::Cancelled => {
            println!("{}", i18n::t("error.stopped"));
            1
        }
        Outcome::Failed(e) => {
            println!("{}", one_line(&e.text()));
            1
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_line_is_printed_for_news_only() {
        let line = Line { percent: 10, text: "Unpacking".into(), at: Instant::now() };
        let state = |overall, step: &str| State { overall, step: step.into(), ..State::default() };
        assert_eq!(news(&line, &state(0.104, "Unpacking")), None);
        assert_eq!(news(&line, &state(0.11, "Unpacking")), Some((11, "Unpacking".into())));
        assert_eq!(news(&line, &state(1.0, "Building\n the game")), Some((99, "Building the game".into())));
    }
}
