// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
//! One tool of the package from its start to its end: its lines as they come, Pause and Cancel, a deadline, its last words.

use super::guard::Guard;
use crate::jobs::Job;
use crate::platform::{self, Priority, Tool};
use crate::{Error, Result};
use std::collections::VecDeque;
use std::io::{BufRead, BufReader, Read};
use std::path::Path;
use std::process::{Command, Stdio};
use std::sync::mpsc::{self, RecvTimeoutError, Sender};
use std::time::{Duration, Instant};

const LOOK: Duration = Duration::from_millis(200);
/// How long a tool asked to stop by its cancel file may take before it is ended.
const PATIENCE: Duration = Duration::from_secs(20);
const LAST_LINES: usize = 12;

pub struct Run<'a> {
    pub job: &'a Job,
    pub priority: Priority,
    /// A tool that watches for a file and then ends by itself (pkp_build.py).
    pub stop_file: Option<&'a Path>,
    pub limit: Option<Duration>,
}

pub struct Ended {
    pub success: bool,
    /// It was ended because memory (or the drive) ran short, by the guard or by the system: no fault of its own.
    pub short: bool,
    /// The end of what it printed, for the log.
    pub last: String,
}

fn read_lines(from: impl Read + Send + 'static, to: Sender<String>) {
    std::thread::spawn(move || {
        for line in BufReader::new(from).split(b'\n').map_while(std::result::Result::ok) {
            if to.send(String::from_utf8_lossy(&line).trim_end().to_string()).is_err() {
                break;
            }
        }
    });
}

impl Run<'_> {
    /// `line` gets every line and says whether it is worth the log. Err: the player stopped it, or it did not start or ran too long.
    pub fn tool(&self, command: Command, line: impl FnMut(&str) -> bool) -> Result<Ended> {
        self.guarded(None, command, line)
    }

    /// The same under a guard, which may end the tool: `Ended::short`.
    pub(super) fn guarded(&self, mut guard: Option<&mut Guard>, mut command: Command, mut line: impl FnMut(&str) -> bool) -> Result<Ended> {
        self.job.check()?;
        let name = command.get_program().to_string_lossy().into_owned();
        let fail = |e: String| Error::new("build.tool_failed").with("tool", &name).detail(e);
        self.job.log(&format!("run {command:?}"));
        command.stdin(Stdio::null()).stdout(Stdio::piped()).stderr(Stdio::piped());
        let mut tool = Tool::spawn(&mut command, self.priority).map_err(|e| fail(e.to_string()))?;
        let (sender, lines) = mpsc::channel();
        if let Some(out) = tool.child().stdout.take() {
            read_lines(out, sender.clone());
        }
        if let Some(err) = tool.child().stderr.take() {
            read_lines(err, sender);
        }
        let started = Instant::now();
        let mut asked: Option<Instant> = None;
        let mut last = VecDeque::new();
        let (mut short, mut orphans) = (false, false);
        loop {
            if !short && guard.as_mut().is_some_and(|guard| guard.watch()) {
                short = true;
                tool.stop(); // its pipes end now, and with them this loop
            }
            if self.job.stopping() {
                match (self.stop_file, asked) {
                    (Some(file), None) => {
                        let _ = std::fs::write(file, b"stop");
                        asked = Some(Instant::now());
                    }
                    (Some(_), Some(at)) if at.elapsed() < PATIENCE => {}
                    _ => {
                        tool.stop();
                        return Err(Error::stopped());
                    }
                }
            }
            if self.limit.is_some_and(|limit| started.elapsed() > limit) {
                tool.stop();
                return Err(fail(format!("no end after {} s", started.elapsed().as_secs())));
            }
            match lines.recv_timeout(LOOK) {
                Ok(text) => {
                    if line(&text) {
                        self.job.log(&text);
                        last.push_back(text);
                        if last.len() > LAST_LINES {
                            last.pop_front();
                        }
                    }
                }
                Err(RecvTimeoutError::Timeout) => {
                    if !orphans {
                        orphans = tool.stop_orphans();
                    }
                }
                Err(RecvTimeoutError::Disconnected) => break,
            }
        }
        let status = tool.child().wait().map_err(|e| fail(e.to_string()))?;
        self.job.check()?;
        let last = Vec::from(last).join(" | ");
        // what ended by itself just before the guard's stop is finished
        let short = !status.success() && (short || platform::killed(status));
        Ok(Ended { success: status.success(), short, last: format!("{status}: {last}") })
    }
}

#[cfg(test)]
#[path = "run_tests.rs"]
mod stop_tests;

#[cfg(test)]
mod tests {
    use super::*;
    use crate::jobs::{Outcome, Stop};
    use std::sync::Arc;

    #[test]
    fn a_tool_that_is_not_there_is_an_error() {
        let outcome = Job::here("tab.setup", Arc::new(|_| ()), |_| (), |job| {
            let run = Run { job, priority: Priority::Low, stop_file: None, limit: None };
            run.tool(Command::new("pkpal-no-such-tool"), |_| true).map(|_| String::new())
        });
        assert!(matches!(outcome, Outcome::Failed(e) if e.key == "build.tool_failed"));
    }

    #[test]
    fn pause_before_the_start_starts_nothing() {
        let outcome = Job::here("tab.setup", Arc::new(|_| ()), |job| job.stop(Stop::Pause), |job| {
            let run = Run { job, priority: Priority::Low, stop_file: None, limit: None };
            run.tool(Command::new("pkpal-no-such-tool"), |_| true).map(|_| String::new())
        });
        assert_eq!(outcome, Outcome::Paused);
    }
}
