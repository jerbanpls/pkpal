// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
//! The guard and a real tool with processes of its own: all of them are gone before anything new starts.
#![cfg(unix)]

use super::tests::{on, ONE};
use crate::build::run::{Ended, Run};
use crate::jobs::Job;
use crate::platform::Priority;
use std::process::Command;

/// A shell that ignores the polite signal and has two children, one of them with a child too; each says its number. `end`: its last line.
fn tool(end: &str) -> Command {
    let mut command = Command::new("sh");
    let sleep = "trap '' TERM; echo process $$; sleep 60 & wait; sleep 60";
    command.args(["-c", &format!("trap '' TERM; echo process $$; sh -c \"{0}\" & sh -c \"{0}\" & {end}", sleep.replace('$', "\\$"))]);
    command
}

fn run(job: &Job, guard: &mut super::Guard, command: Command, mut all_there: impl FnMut()) -> (Ended, usize) {
    let mut processes = Vec::new();
    let run = Run { job, priority: Priority::Low, stop_file: None, limit: None };
    let ended = run.guarded(Some(guard), command, |line| {
        processes.extend(line.strip_prefix("process ").and_then(|n| n.parse::<i32>().ok()));
        if processes.len() == 3 {
            all_there();
        }
        true
    });
    assert_eq!(processes.len(), 3);
    // SAFETY: signal 0 only asks whether the process, or one of its group, is there
    let left = processes.iter().filter(|p| unsafe { libc::kill(**p, 0) == 0 || libc::kill(-processes[0], 0) == 0 }).count();
    (ended.unwrap(), left)
}

#[test]
fn a_tool_the_guard_ends_is_gone_with_all_it_started() {
    on(8, 7.0, |guard, pc, job| {
        guard.start(ONE).unwrap();
        let (ended, left) = run(job, guard, tool("wait; wait; sleep 60"), || {
            pc.free.set(0);
            pc.pass(1);
        });
        assert_eq!((ended.success, ended.short, left), (false, true, 0));
        guard.stopped().unwrap();
    });
}

#[test]
fn what_the_system_ends_is_no_failure_and_leaves_no_orphans() {
    on(8, 7.0, |guard, _, job| {
        guard.start(ONE).unwrap();
        let (ended, left) = run(job, guard, tool("sleep 0.5; kill -9 $$"), || ());
        assert_eq!((ended.success, ended.short, left), (false, true, 0));
    });
}

#[test]
fn a_tool_that_fails_by_itself_is_a_failure() {
    on(8, 7.0, |guard, _, job| {
        guard.start(ONE).unwrap();
        let run = Run { job, priority: Priority::Low, stop_file: None, limit: None };
        let mut command = Command::new("sh");
        command.args(["-c", "exit 3"]);
        let ended = run.guarded(Some(guard), command, |_| true).unwrap();
        assert!(!ended.success && !ended.short);
    });
}
