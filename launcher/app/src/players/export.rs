// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
//! The active player's save as a zip, for the phone, another PC or a console. Inside it is a `save/` folder laid out as the game's
//! (the phone app takes that as it is): `save/account/<user>/`, its `.meta`, and the device save when there is one.

use super::{account, backup, list, zip};
use crate::jobs::Job;
use crate::{fsutil, i18n, Error, Explain, Result};
use std::fs;
use std::io::Write;
use std::path::{Path, PathBuf};

fn collect(job: &Job, path: &Path, name: String, out: &mut Vec<(String, Vec<u8>)>) -> Result<()> {
    job.check()?;
    if path.is_dir() {
        let mut entries: Vec<_> = fs::read_dir(path).or_error("players.export_failed")?.collect::<std::io::Result<_>>().or_error("players.export_failed")?;
        entries.sort_by_key(|e| e.file_name());
        for e in entries {
            collect(job, &e.path(), format!("{name}/{}", e.file_name().to_string_lossy()), out)?;
        }
    } else if path.is_file() {
        out.push((name, fs::read(path).or_error("players.export_failed")?));
    }
    Ok(())
}

/// Writes a zip into `folder` and returns its path; an existing file is never replaced.
pub fn export(job: &Job, game_dir: &Path, folder: &Path) -> Result<PathBuf> {
    super::idle()?;
    let (save, key) = account::locate(game_dir);
    if !save.join("account").join(&key).is_dir() {
        return Err(Error::new("players.no_save"));
    }
    if backup::half_saved(&save, &key) {
        return Err(Error::new("players.save_unfinished"));
    }
    job.phase(i18n::t("players.exporting"), 0.0..1.0);
    let mut files = Vec::new();
    for part in [format!("account/{key}"), format!("account/{key}.meta"), "device".into(), "device.meta".into()] {
        collect(job, &save.join(&part), format!("save/{part}"), &mut files)?;
    }
    let data = zip::write(&files).or_error("players.export_failed")?;
    let player: String = list::load(game_dir)?.active().name.chars().filter(|c| c.is_alphanumeric() || *c == '-' || *c == '_').collect();
    let base = format!("PKPal-save-{}-{}", if player.is_empty() { "player" } else { &player }, fsutil::file_stamp());
    fs::create_dir_all(folder).or_error("players.export_failed")?;
    for i in 1..1000 {
        let target = folder.join(if i == 1 { format!("{base}.zip") } else { format!("{base}-{i}.zip") });
        match fs::File::options().write(true).create_new(true).open(&target) {
            Ok(mut file) => {
                if let Err(e) = file.write_all(&data).and_then(|()| file.sync_all()) {
                    let _ = fs::remove_file(&target);
                    return Err(Error::new("players.export_failed").detail(e));
                }
                return Ok(target);
            }
            Err(e) if e.kind() == std::io::ErrorKind::AlreadyExists => {}
            Err(e) => return Err(Error::new("players.export_failed").detail(e)),
        }
    }
    Err(Error::new("players.export_failed"))
}
