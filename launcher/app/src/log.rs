// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
//! The launcher's own log, `logs/launcher.log` in its data folder: English, one line per event, `<UTC time> <area> <text>`. Two older
//! files are kept. Never write a password, a token or a code into it; care/logs.rs takes names and addresses out before a player shares it.

use std::fs::{self, File, OpenOptions};
use std::io::Write;
use std::path::{Path, PathBuf};
use std::sync::{Mutex, MutexGuard, PoisonError};

pub const FILE: &str = "launcher.log";
const MAX_BYTES: u64 = 1 << 20;
const OLDER: u32 = 2;

struct Log {
    path: PathBuf,
    file: File,
    bytes: u64,
}

/// None until `start`: tests and examples write no log.
static LOG: Mutex<Option<Log>> = Mutex::new(None);

fn lock() -> MutexGuard<'static, Option<Log>> {
    LOG.lock().unwrap_or_else(PoisonError::into_inner)
}

/// `launcher.log.1` is the newest of the older ones.
fn older(path: &Path, n: u32) -> PathBuf {
    path.with_file_name(format!("{FILE}.{n}"))
}

impl Log {
    fn open(path: PathBuf) -> Option<Log> {
        fs::create_dir_all(path.parent()?).ok()?;
        let file = OpenOptions::new().create(true).append(true).open(&path).ok()?;
        let bytes = file.metadata().map_or(0, |m| m.len());
        Some(Log { path, file, bytes })
    }

    fn write(&mut self, line: &str) {
        if self.bytes + line.len() as u64 > MAX_BYTES {
            for n in (1..OLDER).rev() {
                let _ = fs::rename(older(&self.path, n), older(&self.path, n + 1));
            }
            let _ = fs::rename(&self.path, older(&self.path, 1));
            let Some(fresh) = Log::open(self.path.clone()) else { return };
            *self = fresh;
        }
        if self.file.write_all(line.as_bytes()).is_ok() {
            self.bytes += line.len() as u64;
        }
    }
}

/// A log that cannot be opened is no reason not to start.
pub fn start(folder: &Path) {
    *lock() = Log::open(folder.join(FILE));
    line("start", &format!("PKPal {} on {}", env!("CARGO_PKG_VERSION"), crate::platform::OS_NAME));
}

/// `area`: the module or job, one word.
pub fn line(area: &str, text: &str) {
    if let Some(log) = lock().as_mut() {
        let stamp = crate::timefmt::compact(crate::timefmt::now());
        log.write(&format!("{stamp} {area} {}\n", text.trim_end().replace('\n', "\n    ")));
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_full_log_starts_anew_and_keeps_two_older_ones() {
        let dir = crate::fsutil::TestDir::new("log");
        let mut log = Log::open(dir.join(FILE)).unwrap();
        let line = "x".repeat(MAX_BYTES as usize / 2 + 1);
        for n in 0..5 {
            log.write(&format!("{n}{line}"));
        }
        let first = |p: PathBuf| fs::read(p).unwrap()[0] as char;
        assert_eq!((first(dir.join(FILE)), first(older(&log.path, 1)), first(older(&log.path, 2))), ('4', '3', '2'));
        assert_eq!(fs::read_dir(&*dir).unwrap().count(), 3);
    }
}
