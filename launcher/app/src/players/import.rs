// SPDX-License-Identifier: GPL-3.0-or-later
// From Recompia's launcher (saveimport.rs, GPL-3.0-or-later), reshaped by PKPal.
//! Bringing a save over from Eden, Ryujinx, a folder or a zip. The new save is staged beside the live one; the present one is
//! copied to `save-backups/` and moved to `<save folder>.before-<time>/`, which is never removed.

use super::{account, backup, check, swap, zip};
use crate::jobs::Job;
use crate::{fsutil, i18n, Error, Explain, Result};
use std::cmp::Reverse;
use std::fs;
use std::path::{Path, PathBuf};
use std::time::SystemTime;

/// Every folder the game keeps in a player's save. Older saves have no `E00`.
const PARTS: [&str; 4] = ["B00", "E00", "G00", "S00"];

#[derive(Clone, Debug, PartialEq)]
pub struct Found {
    /// "Eden", "Ryujinx".
    pub program: String,
    pub path: PathBuf,
}

/// The newest change below `dir`; links are not followed.
fn newest(dir: &Path) -> Option<SystemTime> {
    let mut latest = None;
    let mut folders = vec![dir.to_path_buf()];
    while let Some(folder) = folders.pop() {
        for entry in fs::read_dir(folder).into_iter().flatten().flatten() {
            let Ok(data) = entry.metadata() else { continue };
            if data.is_dir() {
                folders.push(entry.path());
            } else {
                latest = latest.max(data.modified().ok());
            }
        }
    }
    latest
}

/// Both programs keep the saves of all games side by side, so the game's own files must be there.
fn found_in(eden: Option<PathBuf>, ryujinx: Option<PathBuf>) -> Vec<Found> {
    // Eden does not know the id of an extracted dump: then the second one
    let eden_games = [format!("{:016X}", account::PROGRAM_ID), "0".repeat(16)];
    let ryujinx_games = ["0".to_string(), "1".to_string()];
    let mut found = Vec::new();
    for (program, data, saves, games) in [
        ("Eden", eden, "nand/user/save/0000000000000000", eden_games),
        ("Ryujinx", ryujinx, "bis/user/save", ryujinx_games),
    ] {
        let Some(data) = data else { continue };
        for folder in fs::read_dir(data.join(saves)).into_iter().flatten().flatten() {
            for save in games.iter().map(|g| folder.path().join(g)) {
                if save.join("G00/CMNDAT.BIN").is_file() && save.join("S00/SYDAT.BIN").is_file() {
                    found.push((Reverse(newest(&save)), save, program));
                }
            }
        }
    }
    found.sort();
    found.into_iter().map(|(_, path, program)| Found { program: program.into(), path }).collect()
}

/// Saves of this game where those programs keep them, newest first.
pub fn sources() -> Result<Vec<Found>> {
    let named = |name: &str| std::env::var_os(name).filter(|v| !v.is_empty()).map(PathBuf::from);
    let eden = named("EDEN_DIR").or_else(|| dirs::data_dir().map(|d| d.join("eden")));
    let ryujinx = named("RYUJINX_DIR").or_else(|| dirs::config_dir().map(|d| d.join("Ryujinx")));
    Ok(found_in(eden, ryujinx))
}

fn is_save(dir: &Path) -> bool {
    dir.join("G00").is_dir() && dir.join("S00").is_dir()
}

/// The save in what the player picked: the folder itself, its `save` folder, or the one account save below either (our zip, the
/// phone's, another install), or right in it (the zip of one player's folder). Several: the one of `key`, else the player must pick.
/// Returns also whether there were several.
fn resolve(picked: &Path, key: &str) -> Result<(PathBuf, bool)> {
    let bases = [picked.to_path_buf(), picked.join("save")];
    if let Some(direct) = bases.iter().find(|d| is_save(d)) {
        return Ok((direct.clone(), false));
    }
    let mut accounts: Vec<PathBuf> = [picked.to_path_buf(), picked.join("account"), picked.join("save/account")]
        .iter()
        .flat_map(|a| fs::read_dir(a).into_iter().flatten().flatten().map(|e| e.path()))
        // our own leftovers carry a dot
        .filter(|p| is_save(p) && p.file_name().is_some_and(|n| !n.to_string_lossy().contains('.')))
        .collect();
    if let Some(own) = accounts.iter().find(|p| p.file_name().is_some_and(|n| n == key)) {
        return Ok((own.clone(), accounts.len() > 1));
    }
    match accounts.len() {
        1 => Ok((accounts.remove(0), false)),
        0 => Err(Error::new("players.import_none")),
        _ => Err(Error::new("players.import_many")),
    }
}

/// Whether this account save is a co-op world of Recompia: the world's server keeps its own files beside `account/`. Such a save holds
/// the shared world and no player to go on with alone.
fn is_world(save: &Path) -> bool {
    let account = save.parent().filter(|p| p.file_name().is_some_and(|n| n == "account"));
    account.and_then(Path::parent).is_some_and(|world| world.join("server.toml").is_file() || world.join("world-server").is_dir())
}

fn unpack(zip_file: &Path, into: &Path) -> Result<()> {
    if fs::metadata(zip_file).or_error("players.import_failed")?.len() > zip::LIMIT {
        return Err(Error::new("players.zip_bad"));
    }
    let data = fs::read(zip_file).or_error("players.import_failed")?;
    let files = zip::read(&data).ok_or_else(|| Error::new("players.zip_bad"))?;
    for (name, contents) in files {
        fsutil::write_atomic(&into.join(name), &contents).or_error("players.import_failed")?;
    }
    Ok(())
}

/// Puts the save in `source` (a folder, or a zip made by export.rs) in the place of the active player's, after a copy of that one.
/// The source is only read. Returns the sentence for the end.
pub fn import(job: &Job, game_dir: &Path, source: &Path) -> Result<String> {
    super::idle()?;
    let (save, key) = account::locate(game_dir);
    job.phase(i18n::t("players.importing"), 0.0..1.0);
    if !source.is_dir() {
        let temp = fsutil::temp_beside(&game_dir.join("save-import"));
        let done = unpack(source, &temp).and_then(|()| put(job, game_dir, &save, &key, &temp));
        let _ = fs::remove_dir_all(&temp);
        return done;
    }
    put(job, game_dir, &save, &key, source)
}

/// What the save's files look like now; another program may be playing it.
fn state(from: &Path) -> std::io::Result<Vec<backup::Listing>> {
    PARTS.iter().map(|part| from.join(part)).filter(|part| part.is_dir()).map(|part| backup::listing(&part)).collect()
}

fn put(job: &Job, game_dir: &Path, save: &Path, key: &str, source: &Path) -> Result<String> {
    let (from, several) = resolve(source, key)?;
    let real = |p: &Path| fs::canonicalize(p).unwrap_or_else(|_| p.to_path_buf());
    // another folder in there is fine: a player who was removed from the list, whose save stayed
    if real(&from).starts_with(real(&save.join("account").join(key))) {
        return Err(Error::new("players.import_inside"));
    }
    if is_world(&real(&from)) {
        return Err(Error::new("players.import_world"));
    }
    // another install's save that its game has not finished moving in is part old, part new
    let marker = from.file_name().map(|n| from.with_file_name(format!("{}.commit", n.to_string_lossy())));
    if marker.is_some_and(|m| m.exists()) {
        return Err(Error::new("players.save_unfinished"));
    }
    let accounts = save.join("account");
    fs::create_dir_all(&accounts).or_error("players.import_failed")?;
    let stamp = fsutil::file_stamp();
    let staged = fsutil::temp_beside(&accounts.join(format!("{key}.import-{stamp}")));
    let ready = (|| -> Result<()> {
        let before = state(&from).or_error("players.import_failed")?;
        let mut files = 0;
        for part in PARTS {
            job.check()?;
            if from.join(part).is_dir() {
                files += swap::stage(&from.join(part), &staged.join(part)).or_error("players.import_failed")?;
            }
        }
        if files == 0 {
            return Err(Error::new("players.import_none"));
        }
        if !state(&from).is_ok_and(|after| after == before) {
            return Err(Error::new("players.import_changed"));
        }
        job.check()?;
        check::whole(&staged)?;
        backup::make(game_dir, backup::Kind::Before)?;
        Ok(())
    })();
    if let Err(e) = ready {
        let _ = fs::remove_dir_all(&staged);
        return Err(e);
    }
    let base = save.to_string_lossy().trim_end_matches(['/', '\\']).to_string();
    let aside = (1..1000)
        .map(|i| PathBuf::from(if i == 1 { format!("{base}.before-{stamp}") } else { format!("{base}.before-{stamp}-{i}") }))
        .find(|p| !p.exists())
        .ok_or_else(|| Error::new("players.import_failed"))?;
    // an existing .meta stays: it carries the game's size and owner
    let meta = accounts.join(format!("{key}.meta"));
    let new_meta = (!meta.is_file()).then(|| account::meta_text(key));
    swap::swap(save, key, &staged, new_meta.as_deref().map(str::as_bytes), &aside.join("account")).or_error("players.import_failed")?;
    let mut said = i18n::t("players.imported").to_string();
    if several {
        said = format!("{said} {}", i18n::tf("players.imported_from", &[("folder", &key)]));
    }
    Ok(said)
}

#[cfg(test)]
#[path = "import_tests.rs"]
mod tests;
