// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
//! The last step of Set up: the game's program builds the big shaders for this PC's graphics card (pkp --prepare-shaders), while a
//! progress bar shows. Without it a small graphics chip builds them during the first minutes of play, and the game stands still for it.

use super::run::Run;
use crate::jobs::Job;
use crate::platform::Priority;
use crate::{i18n, paths, Result};
use std::ops::Range;
use std::path::Path;
use std::time::Duration;

/// Far more than a slow PC needs. What is finished by then stays in the driver's cache.
const LIMIT: Duration = Duration::from_secs(30 * 60);

/// "prepare: <done> <total>"
fn counted(line: &str) -> Option<(u64, u64)> {
    let (done, total) = line.strip_prefix("prepare: ")?.split_once(' ')?;
    Some((done.parse().ok()?, total.parse().ok()?))
}

/// The list is what the run before it (warmup) loaded. A failure only means that the game builds them itself: it is logged, and Set up
/// goes on.
pub(super) fn run(job: &Job, game_dir: &Path, threads: usize, priority: Priority, share: Range<f32>) -> Result<()> {
    job.phase(i18n::t("build.step_prepare"), share);
    super::beside::refresh(game_dir)?;
    let mut command = std::process::Command::new(paths::game_exe(game_dir));
    command.current_dir(game_dir).arg("--prepare-shaders").args(["--threads", &threads.to_string()]);
    command.arg("--log").arg(game_dir.join("shader_cache").join("prepare.log"));
    let tool = Run { job, priority, stop_file: None, limit: Some(LIMIT) };
    let ended = tool.tool(command, |line| match counted(line) {
        Some((done, total)) => {
            job.progress(done, total, "");
            false
        }
        None => true,
    });
    match ended {
        Err(e) if e.is_stopped() => return Err(e),
        Err(e) => job.log(&e.log_line()),
        Ok(ended) => job.log(&ended.last),
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn only_progress_lines_are_counted() {
        assert_eq!(counted("prepare: 12 479"), Some((12, 479)));
        assert_eq!(counted("prepare: done compute=479 programs=0"), None);
        assert_eq!(counted("prepare: ready"), None);
        assert_eq!(counted("something else"), None);
    }
}
