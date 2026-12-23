// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
//! Settings of the game, in pkp.ini and controls.ini and the active player's own files over them. This module alone knows which file
//! a key is in; pages and other modules name file, section and key as runtime/docs/CONFIG.md does.

use super::scope::{self, Scope};
use super::read_ini;
use crate::ini::Ini;
use crate::{fsutil, paths, Error, Explain, Result};
use std::path::{Path, PathBuf};

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum File {
    /// pkp.ini
    Game,
    /// controls.ini
    Controls,
}

/// `Key(File::Controls, "display", "vsync")`
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Key(pub File, pub &'static str, pub &'static str);

fn shared(game_dir: &Path, file: File) -> PathBuf {
    game_dir.join(match file {
        File::Game => paths::PKP_INI,
        File::Controls => paths::CONTROLS_INI,
    })
}

/// The player's own file that holds `key`, if pkp.ini names one for it.
fn players_file(game_dir: &Path, key: Key) -> Option<PathBuf> {
    let Key(file, section, name) = key;
    let (scope, pointer) = match file {
        File::Game => (scope::pkp_scope(section, name), "player_ini"),
        File::Controls => (scope::controls_scope(section, Some(name)), "player_controls"),
    };
    if scope != Scope::Player {
        return None;
    }
    let value = read_ini(&game_dir.join(paths::PKP_INI)).get("play", pointer)?;
    let path = Some(value.trim()).filter(|v| !v.is_empty()).map(|v| game_dir.join(v))?;
    (path != shared(game_dir, file)).then_some(path)
}

/// As the game will see it for the active player. None: not set, the game's own default counts.
pub fn get(game_dir: &Path, key: Key) -> Result<Option<String>> {
    let path = match players_file(game_dir, key) {
        // a controls file that is not there yet: the game makes it from the shared one
        Some(own) if key.0 == File::Game || own.is_file() => own,
        _ => shared(game_dir, key.0),
    };
    Ok(read_ini(&path).get(key.1, key.2))
}

/// The file as it is to be edited.
fn to_edit(game_dir: &Path, path: &Path, file: File) -> Result<Ini> {
    if file == File::Game || path.is_file() {
        return Ini::read(path);
    }
    let base = shared(game_dir, file);
    if !base.is_file() {
        return Err(Error::new("players.no_controls"));
    }
    Ok(scope::controls_player_part(&Ini::read(&base)?))
}

/// Writes one line per value, all of them or none, and nothing else in the files. None removes the line. Refused while the game runs,
/// which writes these files when it ends.
pub fn set(game_dir: &Path, values: &[(Key, Option<&str>)]) -> Result<()> {
    super::idle()?;
    let mut edits: Vec<(PathBuf, Ini, Option<Vec<u8>>)> = Vec::new();
    for &(key, value) in values {
        let path = players_file(game_dir, key).unwrap_or_else(|| shared(game_dir, key.0));
        let at = match edits.iter().position(|e| e.0 == path) {
            Some(at) => at,
            None => {
                let before = match std::fs::read(&path) {
                    Ok(bytes) => Some(bytes),
                    Err(e) if e.kind() == std::io::ErrorKind::NotFound => None,
                    Err(e) => return Err(Error::new("error.read_settings").with("file", path.display()).detail(e)),
                };
                let ini = to_edit(game_dir, &path, key.0)?;
                edits.push((path, ini, before));
                edits.len() - 1
            }
        };
        match value {
            Some(v) => edits[at].1.set(key.1, key.2, v),
            None => {
                edits[at].1.remove(key.1, key.2);
            }
        }
    }
    for (done, (path, ini, before)) in edits.iter().enumerate() {
        if before.is_none() && ini.all().is_empty() {
            continue; // removing from a file that is not there
        }
        if let Err(e) = ini.write(path) {
            for (path, _, before) in &edits[..done] {
                match before {
                    Some(bytes) => fsutil::write_atomic(path, bytes).or_error("error.save_settings").map_err(|e| e.with("file", path.display()))?,
                    None => drop(std::fs::remove_file(path)),
                }
            }
            return Err(e);
        }
    }
    Ok(())
}


#[cfg(test)]
#[path = "settings_tests.rs"]
mod tests;
