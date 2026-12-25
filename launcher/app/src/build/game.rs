// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
//! The game's build, on the player's PC and from their own files. pkp_build.py does the work and keeps what is finished; this
//! starts it, shows how far it is, and asks it what is left.

use super::run::Run;
use super::{guard, tools};
use crate::jobs::Job;
use crate::platform::{Priority, Tool};
use crate::{log, paths, Error, Result};
use std::io::Read;
use std::ops::Range;
use std::path::Path;
use std::process::Stdio;

/// What the script says about the finished build.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Built {
    Current,
    /// Only a relink is left.
    Relink,
    Outdated,
    Never,
}

/// Why a build is not current goes to the log.
pub fn state(game_dir: &Path) -> Result<Built> {
    let done = game_dir.join("build").join("done.json").is_file() && paths::game_exe(game_dir).is_file();
    if !done {
        return Ok(Built::Never);
    }
    let failed = |detail: String| Error::new("build.tool_failed").with("tool", "pkp_build.py").detail(detail);
    let mut command = tools::script(&tools::build_script());
    command.arg("--check").arg("--game").arg(game_dir).stdin(Stdio::null()).stdout(Stdio::piped()).stderr(Stdio::piped());
    let mut tool = Tool::spawn(&mut command, Priority::Normal).map_err(|e| failed(e.to_string()))?;
    let (mut said, mut answer) = (Vec::new(), Vec::new());
    if let Some(mut errors) = tool.child().stderr.take() {
        errors.read_to_end(&mut said).map_err(|e| failed(e.to_string()))?;
    }
    if let Some(mut out) = tool.child().stdout.take() {
        out.read_to_end(&mut answer).map_err(|e| failed(e.to_string()))?;
    }
    let built = match tool.child().wait().map_err(|e| failed(e.to_string()))?.code() {
        Some(0) => return Ok(Built::Current),
        Some(4) => Built::Relink,
        Some(3) => Built::Outdated,
        _ => return Err(failed(String::from_utf8_lossy(&said).trim().into())),
    };
    log::line("build", &format!("the build is not current: {}", String::from_utf8_lossy(&answer).trim()));
    Ok(built)
}

/// A line of the script: `@progress <phase> <done> <total> <text>`.
fn progress_of(line: &str) -> Option<(&str, u64, u64, &str)> {
    let mut parts = line.strip_prefix("@progress ")?.splitn(4, ' ');
    let (phase, done, total) = (parts.next()?, parts.next()?.parse().ok()?, parts.next()?.parse().ok()?);
    Some((phase, done, total, parts.next().unwrap_or("")))
}

/// Where a phase of the script lies in the whole of its share, and its text.
fn step(phase: &str) -> (&'static str, Range<f32>) {
    match phase {
        "verify" => ("build.step_verify", 0.0..0.05),
        "lift" => ("build.step_lift", 0.05..0.3),
        "compile" => ("build.step_compile", 0.3..0.9),
        "link" => ("build.step_link", 0.9..0.98),
        _ => ("build.step_finish", 0.98..1.0),
    }
}

/// Builds what is not built yet. `share`: what this takes of the whole job.
pub fn build(job: &Job, game_dir: &Path, exefs: &Path, jobs: usize, gentle: bool, share: Range<f32>) -> Result<()> {
    let folder = game_dir.join("build");
    std::fs::create_dir_all(&folder).map_err(|e| Error::new("files.cannot_write").with("folder", folder.display()).detail(e))?;
    let stop_file = folder.join("cancel");
    let _ = std::fs::remove_file(&stop_file); // left by an earlier Pause
    let mut command = tools::script(&tools::build_script());
    command.arg("--exefs").arg(exefs).arg("--game").arg(game_dir).args(["--jobs", &jobs.to_string()]);
    let priority = if gentle { Priority::Idle } else { Priority::Low };
    let run = Run { job, priority, stop_file: Some(&stop_file), limit: None };
    let width = share.end - share.start;
    let mut at = String::new();
    let mut error = String::new();
    let mut short = None;
    let mut step_text = None; // the step's own, while the script waits for memory
    let ended = run.tool(command, |line| {
        let Some((phase, done, total, text)) = progress_of(line) else {
            match line.split_once(' ').unwrap_or((line, "")) {
                ("@error", said) => error = said.into(),
                ("@paused", _) => step_text = Some(job.reword(crate::i18n::t("build.paused_memory").into())),
                ("@resumed", _) => {
                    step_text.take().map(|text| job.reword(text));
                }
                ("@short", what) => short = Some(what.to_string()),
                _ => {}
            }
            return true;
        };
        let (key, part) = step(phase);
        if at != phase {
            at = phase.into();
            job.phase(crate::i18n::t(key), share.start + width * part.start..share.start + width * part.end);
        }
        job.progress(done, total, text);
        false
    })?;
    if ended.success {
        return Ok(());
    }
    let error = format!("{error} ({})", ended.last);
    Err(match short.as_deref() {
        Some("drive") => Error::new("build.drive_full").detail(error),
        Some(_) => guard::no_memory().detail(error),
        None => Error::new("build.game_failed").detail(error),
    })
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn the_scripts_progress_is_read() {
        assert_eq!(progress_of("@progress compile 3 10 Compiling: 3 of 10"), Some(("compile", 3, 10, "Compiling: 3 of 10")));
        assert_eq!(progress_of("@error no"), None);
        assert_eq!(progress_of("@progress lift x 1 a"), None);
    }
}
