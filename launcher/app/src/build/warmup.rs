// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
//! One run of the game without window or sound after Set up, to collect the shaders it builds while it runs. It plays a save folder
//! of its own: the player's saves are never touched.

use super::guard::Guard;
use super::run::Run;
use super::shaders::{self, MISSING, RUNTIME};
use crate::jobs::Job;
use crate::platform::Priority;
use crate::{i18n, paths, Error, Result};
use std::ops::Range;
use std::path::Path;
use std::time::Duration;

/// The opening asks for its run-time blocks about 3 to 25 s after the start.
const SECONDS: u64 = 60;

/// No run has collected anything yet.
fn wanted(game_dir: &Path) -> bool {
    !game_dir.join(RUNTIME).join("manifest.tsv").is_file()
}

/// A game that fails here only means fewer shaders were collected: it is logged, and Set up goes on.
pub(super) fn run(job: &Job, game_dir: &Path, share: Range<f32>) -> Result<()> {
    let mut guard = Guard::for_game(job, game_dir);
    if wanted(game_dir) && !guard.has_room() {
        job.log("the first run in the background is left out: too little memory is free");
    } else if wanted(game_dir) {
        job.phase(i18n::t("build.step_warmup"), share);
        let scratch = game_dir.join("shader_cache").join("warmup");
        let _ = std::fs::remove_dir_all(&scratch);
        let save = scratch.join("save");
        std::fs::create_dir_all(&save).map_err(|e| Error::new("build.shaders_failed").detail(e))?;
        super::beside::refresh(game_dir)?;
        let mut command = std::process::Command::new(paths::game_exe(game_dir));
        command.current_dir(game_dir).arg("--headless").args(["--max-seconds", &SECONDS.to_string()]);
        command.arg("--log").arg(scratch.join("warmup.log"));
        // environment variables win over pkp.ini
        command.env("NXRT_FS_SAVE_DIR", &save).env("NXRT_NVN_DUMP_MISSING", MISSING).env("NXRT_AUDIO_SINK", "null");
        // a first start also translates its first blocks
        let tool = Run { job, priority: Priority::Low, stop_file: None, limit: Some(Duration::from_secs(SECONDS + 240)) };
        match tool.guarded(Some(&mut guard), command, |_| true) {
            Err(e) if e.is_stopped() => return Err(e),
            Err(e) => job.log(&e.log_line()),
            Ok(ended) => job.log(&ended.last),
        }
        let _ = std::fs::remove_dir_all(&scratch);
    }
    match shaders::add_missing(job, game_dir) {
        Err(e) if e.is_stopped() => Err(e),
        Err(e) => {
            job.log(&e.log_line());
            Ok(())
        }
        Ok(_) => Ok(()),
    }
}
