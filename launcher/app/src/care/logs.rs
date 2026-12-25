// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
//! The logs in one zip for a bug report: the game's logs and reports, Set up's log, the launcher's log, pkp.ini and controls.ini.
//! All of it goes through care/redact.rs. No save, no launcher.json, no profile file. Nothing is sent: this module only writes a file.

use super::redact::{self, Private};
use super::zipout::ZipOut;
use crate::jobs::Job;
use crate::{fsutil, i18n, log, paths, Error, Explain, Result};
use std::io::{Read, Seek, SeekFrom};
use std::path::{Path, PathBuf};

/// The most of one file that goes in: its end, where the failure is.
const MAX_FILE: u64 = 8 << 20;

/// What the game and Set up write into the game folder (the game keeps the logs of five launches).
const GAME_LOGS: [&str; 11] = [
    "pkp.log", "pkp.log.prev", "pkp.log.prev2", "pkp.log.prev3", "pkp.log.prev4", "pkp_crash.txt", "pkp_freeze.txt", "pkp_fatal.txt",
    "pkp_stderr.txt", "setup.log", "setup.log.prev",
];

/// Writes the zip into `folder` and returns its path. Names of people and PCs, home folders, addresses, passwords, codes and ids are
/// taken out. Nothing is sent: the player shares the file.
pub fn collect(job: &Job, game_dir: &Path, folder: &Path) -> Result<PathBuf> {
    job.phase(i18n::t("care.logs.collecting"), 0.0..1.0);
    let private = Private::of_this_pc(game_dir);
    let zip = bundle(job, game_dir, &paths::log_dir(), &private)?;
    let file = folder.join(format!("PKPal-logs-{}.zip", fsutil::file_stamp()));
    fsutil::write_atomic(&file, &zip).or_error("care.logs.failed").map_err(|e| e.with("folder", folder.display()))?;
    Ok(file)
}

fn bundle(job: &Job, game_dir: &Path, launcher_logs: &Path, private: &Private) -> Result<Vec<u8>> {
    let older = |n: u32| format!("{}.{n}", log::FILE);
    let mut files: Vec<(String, PathBuf)> = GAME_LOGS.iter().map(|n| (format!("logs/{n}"), game_dir.join(n))).collect();
    for name in [log::FILE.to_string(), older(1), older(2)] {
        files.push((format!("launcher/{name}"), launcher_logs.join(name)));
    }
    let inis = [paths::PKP_INI, paths::CONTROLS_INI];
    files.extend(inis.iter().map(|n| (format!("settings/{n}"), game_dir.join(n))));

    let mut zip = ZipOut::new();
    let system = format!("PKPal {} on {}\n", env!("CARGO_PKG_VERSION"), crate::platform::OS_NAME);
    zip.add("system.txt", system.as_bytes()).or_error("error.internal")?;
    for (i, (name, path)) in files.iter().enumerate() {
        job.check()?;
        job.progress(i as u64, files.len() as u64, name);
        let Some(mut text) = tail_of(path) else { continue };
        if name.starts_with("settings/") {
            text = redact::redact_ini(&text);
        }
        zip.add(name, redact::redact(&text, private).as_bytes()).map_err(|e| Error::new("error.internal").detail(e))?;
    }
    Ok(zip.finish())
}

/// The end of `path` (at most `MAX_FILE` bytes, from a line start) as text; None when it is missing or empty.
fn tail_of(path: &Path) -> Option<String> {
    let mut f = std::fs::File::open(path).ok()?;
    let len = f.metadata().ok()?.len();
    let cut = len > MAX_FILE;
    if cut {
        f.seek(SeekFrom::Start(len - MAX_FILE)).ok()?;
    }
    let mut bytes = Vec::new();
    f.take(MAX_FILE).read_to_end(&mut bytes).ok()?;
    let mut text = String::from_utf8_lossy(&bytes).into_owned();
    if cut {
        // the first line is a piece of one and could be half of a name: without a line end it goes whole
        let from = text.find('\n').map_or(text.len(), |i| i + 1);
        text = format!("[earlier lines left out]\n{}", &text[from..]);
    }
    Some(text).filter(|t| !t.is_empty())
}

#[cfg(test)]
#[path = "logs_tests.rs"]
mod tests;
