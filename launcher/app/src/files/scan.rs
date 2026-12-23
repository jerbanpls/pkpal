// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
//! What a file or folder holds. Reads only; a package is looked at without unpacking it.

use super::{dump, unpack};
use crate::{paths, Error, Result};
use std::path::{Path, PathBuf};
use std::time::SystemTime;

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Kind {
    Nup,
    Nx,
    /// Already unpacked.
    Folder,
}

/// Game files Set up can use.
#[derive(Clone, Debug, PartialEq)]
pub struct GameFiles {
    pub path: PathBuf,
    pub kind: Kind,
    /// As the player knows it, "3.0.0"; empty: a package that does not say before it is unpacked.
    pub version: String,
    pub bytes: u64,
    /// The ids of the add-ons inside.
    pub add_ons: Vec<String>,
}

/// What `path` holds. Err, each with its own text: no game files, another game, an older version ("update your game and dump it
/// again"), files missing or damaged.
pub fn check(path: &Path) -> Result<GameFiles> {
    if path.is_dir() {
        return folder(path);
    }
    let package = unpack::open(path)?;
    if package.programs().is_empty() {
        return Err(Error::new("files.other_game").detail("no base game or update in the package"));
    }
    let add_ons = package.add_ons().map_err(|e| Error::new("files.damaged").detail(e))?;
    let kind = if package.label() == ".nx" { Kind::Nx } else { Kind::Nup };
    Ok(GameFiles {
        path: path.to_path_buf(),
        kind,
        // the version is told by the program inside, which is read while unpacking
        version: String::new(),
        bytes: path.metadata().map_or(0, |m| m.len()),
        add_ons: add_ons.iter().map(|(id, _)| format!("{id:016X}")).collect(),
    })
}

fn folder(path: &Path) -> Result<GameFiles> {
    let report = dump::scan(&path.to_string_lossy());
    let Some(chosen) = report.chosen else {
        return Err(Error::new(report.problem).detail(report.errors.join(" ")));
    };
    let builds = dump::supported().unwrap_or_default();
    let id = dump::main_build_id(&Path::new(&chosen.exefs).join("main"));
    let version = builds.iter().find(|b| Some(&b.main_build_id) == id.as_ref()).map_or_else(String::new, |b| b.version.clone());
    Ok(GameFiles { path: path.to_path_buf(), kind: Kind::Folder, version, bytes: chosen.romfs_bytes, add_ons: report.aoc })
}

/// Packages to offer without a file window: beside the launcher and in Downloads, not in folders below them. Newest first.
pub fn candidates() -> Vec<PathBuf> {
    let folders = [Some(paths::program_dir()), dirs::download_dir()];
    packages_in(folders.iter().flatten())
}

fn packages_in<'a>(folders: impl Iterator<Item = &'a PathBuf>) -> Vec<PathBuf> {
    let mut found: Vec<(SystemTime, PathBuf)> = Vec::new();
    for folder in folders {
        for entry in std::fs::read_dir(folder).into_iter().flatten().flatten() {
            let path = entry.path();
            let is_package = path.extension().is_some_and(|e| e.eq_ignore_ascii_case("nup") || e.eq_ignore_ascii_case("nx"));
            if is_package && path.is_file() && !found.iter().any(|(_, p)| *p == path) {
                let made = entry.metadata().and_then(|m| m.modified()).unwrap_or(SystemTime::UNIX_EPOCH);
                found.push((made, path));
            }
        }
    }
    found.sort_by_key(|(made, _)| std::cmp::Reverse(*made));
    found.into_iter().map(|(_, path)| path).collect()
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn only_packages_right_in_the_folder_are_offered() {
        let dir = crate::fsutil::TestDir::new("candidates");
        for name in ["a.nup", "b.NX", "c.zip", "below/d.nup"] {
            crate::fsutil::write_atomic(&dir.join(name), b"x").unwrap();
        }
        let folder = dir.to_path_buf();
        let mut names: Vec<_> = packages_in([&folder, &folder].into_iter()).iter().map(|p| p.file_name().unwrap().to_owned()).collect();
        names.sort();
        assert_eq!(names, ["a.nup", "b.NX"]);
    }

    #[test]
    fn what_is_no_game_has_its_own_text() {
        let dir = crate::fsutil::TestDir::new("nogame");
        assert_eq!(check(&dir).unwrap_err().key, "files.none");
        std::fs::write(dir.join("a.txt"), b"hello").unwrap();
        assert_eq!(check(&dir.join("a.txt")).unwrap_err().key, "files.none");
        std::fs::write(dir.join("a.nup"), b"NUP\x01 cut off").unwrap();
        assert_eq!(check(&dir.join("a.nup")).unwrap_err().key, "files.damaged");
    }
}
