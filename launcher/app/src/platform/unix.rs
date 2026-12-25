// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
//! What Linux and macOS do the same way.

use super::Priority;
use std::os::unix::process::CommandExt;
use std::process::{Child, Command};
use std::sync::atomic::{AtomicBool, AtomicPtr, Ordering};
use std::time::{Duration, Instant};

/// How long a tool may take to end by itself: pkp_build.py ends its compilers in that time.
const PATIENCE: Duration = Duration::from_secs(3);

pub fn wake_pointer() {}

/// The tool leads a process group; its children are in it unless they leave on purpose.
pub struct Group;

impl Group {
    pub fn stop(&self, child: &mut Child) {
        let group = -(child.id() as i32); // still ours: the child was not waited for
        // SAFETY: plain system calls
        unsafe { libc::kill(group, libc::SIGTERM) };
        let asked = Instant::now();
        while asked.elapsed() < PATIENCE && !ended(child) {
            std::thread::sleep(Duration::from_millis(20));
        }
        unsafe { libc::kill(group, libc::SIGKILL) };
        let _ = child.wait();
        self.wait_until_gone(group);
    }

    /// What `child` started, after it has ended alone: the system may end only the first of them.
    pub fn stop_rest(&self, child: &Child) {
        let group = -(child.id() as i32);
        // SAFETY: a plain system call; the number stays the group's as long as one of it is left
        unsafe { libc::kill(group, libc::SIGKILL) };
        self.wait_until_gone(group);
    }

    /// Their memory is free only then.
    fn wait_until_gone(&self, group: i32) {
        let asked = Instant::now();
        // SAFETY: signal 0 only asks whether one of the group is there
        while asked.elapsed() < PATIENCE && unsafe { libc::kill(group, 0) } == 0 {
            std::thread::sleep(Duration::from_millis(20));
        }
    }
}

/// Without taking its end from the system, so that its number (and the group's) cannot go to another process meanwhile.
fn ended(child: &Child) -> bool {
    // SAFETY: info is a valid out pointer; zeroed is what waitid leaves when nothing ended
    unsafe {
        let mut info: libc::siginfo_t = std::mem::zeroed();
        let rc = libc::waitid(libc::P_PID, child.id() as libc::id_t, &mut info, libc::WEXITED | libc::WNOHANG | libc::WNOWAIT);
        rc != 0 || info.si_signo != 0
    }
}

pub fn group_leader(command: &mut Command, priority: Priority) {
    let nice = match priority {
        Priority::Normal => 0,
        Priority::Low => 10,
        Priority::Idle => 19,
    };
    command.process_group(0);
    // SAFETY: nice is allowed between fork and exec
    unsafe {
        command.pre_exec(move || {
            libc::nice(nice);
            Ok(())
        });
    }
}

/// The system ended it (signal 9), as Linux does when memory runs out; or somebody else did.
pub fn killed(status: std::process::ExitStatus) -> bool {
    use std::os::unix::process::ExitStatusExt;
    status.signal() == Some(libc::SIGKILL)
}

static FLAG: AtomicPtr<AtomicBool> = AtomicPtr::new(std::ptr::null_mut());

pub fn catch_interrupt(flag: &'static AtomicBool) {
    extern "C" fn on_signal(_: libc::c_int) {
        // SAFETY: null or the 'static flag given below; an atomic store is allowed in a signal handler
        if let Some(flag) = unsafe { FLAG.load(Ordering::SeqCst).as_ref() } {
            flag.store(true, Ordering::SeqCst);
        }
    }
    FLAG.store(std::ptr::from_ref(flag).cast_mut(), Ordering::SeqCst);
    // SAFETY: the handler has the type the system wants, and the mask is initialized
    unsafe {
        let mut action: libc::sigaction = std::mem::zeroed();
        action.sa_sigaction = on_signal as extern "C" fn(libc::c_int) as libc::sighandler_t;
        action.sa_flags = libc::SA_RESTART;
        libc::sigemptyset(&mut action.sa_mask);
        for signal in [libc::SIGINT, libc::SIGTERM] {
            libc::sigaction(signal, &action, std::ptr::null_mut());
        }
    }
}

pub fn attach_console() {}

/// The variables of the C library, in its order.
pub fn language_of_environment() -> Option<String> {
    let set = |name: &str| std::env::var(name).ok().filter(|v| !v.is_empty());
    ["LC_ALL", "LC_MESSAGES", "LANG"].into_iter().find_map(set)
}

pub fn pc_name() -> Option<String> {
    let mut name = [0u8; 256];
    // SAFETY: the size is that of the buffer
    let got = unsafe { libc::gethostname(name.as_mut_ptr().cast(), name.len()) } == 0;
    let end = name.iter().position(|&b| b == 0).unwrap_or(name.len());
    let name = String::from_utf8_lossy(&name[..end]);
    // "kitchen.local": the logs may write the short form
    got.then(|| name.split('.').next().unwrap_or_default().to_string()).filter(|n| !n.is_empty())
}

pub fn tar() -> Command {
    Command::new("tar")
}
