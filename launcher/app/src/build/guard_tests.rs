// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
//! The guard on a made-up PC, whose clock runs only while it sleeps or a test says so.

use super::*;
use crate::jobs::{Outcome, Stop};
use std::cell::{Cell, RefCell};
use std::rc::Rc;
use std::sync::Arc;

#[derive(Default)]
pub(super) struct Made {
    total: Cell<u64>,
    pub free: Cell<u64>,
    drive: Cell<u64>,
    now: Cell<Duration>,
    /// (when, free memory from then on)
    later: RefCell<Vec<(u64, u64)>>,
}

impl Made {
    pub fn pass(&self, seconds: u64) {
        self.now.set(self.now.get() + Duration::from_secs(seconds));
        self.later.borrow_mut().retain(|(at, free)| {
            let due = self.now.get() >= Duration::from_secs(*at);
            if due {
                self.free.set(*free);
            }
            !due
        });
    }
}

impl Pc for Rc<Made> {
    fn memory(&self) -> Option<Memory> {
        (self.total.get() > 0).then(|| Memory { total: self.total.get(), free: self.free.get() })
    }
    fn drive(&self) -> Option<u64> {
        Some(self.drive.get())
    }
    fn now(&self) -> Duration {
        self.now.get()
    }
    fn sleep(&self, time: Duration) {
        self.pass(time.as_secs());
    }
}

pub(super) const ONE: Need = Need { kept: 0, per_job: GB };

/// Runs `test` with a guard of 8 jobs at most on a PC with so much memory, in GB; returns what the job logged.
pub(super) fn on(total: u64, free: f64, test: impl FnOnce(&mut Guard, &Made, &Job)) -> Vec<String> {
    let pc = Rc::new(Made::default());
    pc.total.set(total * GB);
    pc.free.set(gb(free));
    pc.drive.set(50 * GB);
    let mut lines = Vec::new();
    let outcome = Job::here("tab.setup", Arc::new(|_| ()), |_| (), |job| {
        test(&mut Guard::on(job, Box::new(pc.clone()), 8), &pc, job);
        lines = job.snapshot().lines;
        Ok(String::new())
    });
    assert!(matches!(outcome, Outcome::Done(_)), "{outcome:?}");
    lines
}

fn gb(count: f64) -> u64 {
    (count * GB as f64) as u64
}

fn jobs(guard: &mut Guard, need: Need) -> usize {
    guard.start(need).unwrap().jobs
}

#[test]
fn all_but_one_of_few_threads_and_all_but_two_of_many() {
    assert_eq!([0, 1, 2, 3, 4, 5, 6, 8, 16].map(jobs_on), [1, 1, 1, 2, 3, 3, 4, 6, 14]);
}

#[test]
fn only_as_many_jobs_as_fit_beside_the_room() {
    on(32, 30.0, |guard, _, _| assert_eq!(jobs(guard, ONE), 8));
    on(8, 5.5, |guard, _, _| assert_eq!(jobs(guard, ONE), 3)); // 2 stay free
    on(8, 5.5, |guard, _, _| assert_eq!(jobs(guard, Need { kept: GB, per_job: GB }), 2));
    // no room is one job, never no limit
    on(8, 2.0, |guard, _, _| assert_eq!(jobs(guard, ONE), 1));
    on(8, 1.5, |guard, _, _| assert_eq!(jobs(guard, ONE), 1));
    let said = on(0, 0.0, |guard, _, _| assert_eq!((guard.start(ONE).unwrap().spare, jobs(guard, ONE)), (0, 8)));
    assert!(said[0].contains("not known"));
}

#[test]
fn it_waits_for_memory_says_so_and_goes_on_alone() {
    let said = on(8, 0.5, |guard, pc, job| {
        job.phase("the step", 0.0..1.0);
        *pc.later.borrow_mut() = vec![(40, gb(6.0))];
        assert_eq!(jobs(guard, ONE), 4);
        assert_eq!((pc.now.get().as_secs(), job.snapshot().step.as_str()), (40, "the step"));
    });
    assert_eq!(said.iter().filter(|l| l.contains("paused")).count(), 1);
    assert!(said.iter().any(|l| l.contains("goes on after a pause of 40 s")));
}

#[test]
fn it_gives_up_after_half_an_hour_but_a_pause_of_the_players_ends_it_at_once() {
    on(8, 0.5, |guard, pc, job| {
        assert_eq!(guard.start(ONE).err().unwrap().key, "build.no_memory");
        assert!((1800..1810).contains(&pc.now.get().as_secs()));
        job.stop(Stop::Pause);
        assert!(guard.start(ONE).err().unwrap().is_stopped());
    });
}

#[test]
fn a_short_moment_ends_the_tool_and_halves_the_jobs() {
    let said = on(8, 7.0, |guard, pc, _| {
        assert_eq!(jobs(guard, ONE), 5);
        pc.free.set(gb(1.5)); // below the room: nothing new, but what runs goes on
        assert!(!guard.watch() && guard.may_be_memory());
        pc.free.set(gb(0.9));
        assert!(!guard.watch(), "it looks once a second");
        pc.pass(1);
        assert!(guard.watch());
        guard.stopped().unwrap();
        pc.free.set(gb(7.0));
        assert_eq!(jobs(guard, ONE), 2);
    });
    assert!(said.iter().any(|l| l.contains("memory ran short (1 times so far)")), "{said:?}");
}

#[test]
fn one_more_job_after_two_quiet_minutes_which_start_over_below_the_room() {
    on(8, 7.0, |guard, pc, _| {
        let look = |guard: &mut Guard, seconds: u64| (0..seconds).for_each(|_| {
            pc.pass(1);
            assert!(!guard.watch());
        });
        guard.jobs = 1;
        look(guard, 119);
        assert_eq!(guard.jobs, 1);
        pc.free.set(gb(1.9));
        look(guard, 1);
        pc.free.set(gb(7.0));
        look(guard, 119);
        assert_eq!(guard.jobs, 1);
        look(guard, 1);
        assert_eq!(guard.jobs, 2);
        look(guard, 3600);
        assert_eq!(guard.jobs, 8);
    });
}

#[test]
fn one_that_is_too_big_waits_longer_each_time_or_for_more_memory() {
    on(8, 3.0, |guard, pc, _| {
        let big = Need { kept: 0, per_job: gb(2.5) };
        assert_eq!(jobs(guard, big), 1);
        guard.stopped().unwrap();
        assert_eq!(jobs(guard, big), 1);
        assert_eq!(pc.now.get().as_secs(), 60);
        guard.stopped().unwrap();
        assert_eq!(jobs(guard, big), 1);
        assert_eq!(pc.now.get().as_secs(), 180);
        guard.stopped().unwrap();
        *pc.later.borrow_mut() = vec![(190, gb(3.3))];
        assert_eq!(jobs(guard, big), 1);
        assert_eq!(pc.now.get().as_secs(), 190);
        while guard.stopped().is_ok() && guard.start(big).is_ok() {}
        assert!(pc.now.get() < Duration::from_secs(2 * 3600), "it ends");
    });
}

#[test]
fn one_that_lost_its_memory_to_another_program_does_not_wait() {
    on(8, 7.0, |guard, pc, _| {
        guard.most = 1;
        guard.jobs = 1;
        assert_eq!(jobs(guard, ONE), 1);
        pc.free.set(0);
        assert!(guard.watch());
        guard.stopped().unwrap();
        *pc.later.borrow_mut() = vec![(5, gb(6.0))];
        assert_eq!(jobs(guard, ONE), 1);
        assert_eq!(pc.now.get().as_secs(), 5);
    });
}

#[test]
fn a_full_drive_ends_it() {
    on(8, 7.0, |guard, pc, _| {
        jobs(guard, ONE);
        pc.drive.set(DRIVE_ROOM - 1);
        assert!(guard.watch());
        assert_eq!(guard.stopped().unwrap_err().key, "build.drive_full");
        assert_eq!(guard.start(ONE).err().unwrap().key, "build.drive_full");
    });
}
