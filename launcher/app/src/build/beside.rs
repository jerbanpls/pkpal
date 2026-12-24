// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
//! The package's files the game loads from its own folder. A game folder that is not the package's gets a copy of them, and the new ones
//! after an update: pkp_build.py links nothing when only the runtime changed.

use crate::{fsutil, log, paths, platform, Error, Result};
use std::path::Path;
use std::{fs, io};

/// Before each start of the game.
pub fn refresh(game_dir: &Path) -> Result<()> {
    for (source, name) in platform::beside_game(&paths::program_dir()) {
        let copied = refresh_one(&source, &game_dir.join(name)).map_err(|e| Error::new("play.start_failed").detail(format!("{name}: {e}")))?;
        if copied > 0 {
            log::line("play", &format!("{name}: {copied} files from the package"));
        }
    }
    Ok(())
}

/// Copies a file, or a folder's files, where the target is missing or another one. Files only the target has stay. Returns how many.
fn refresh_one(source: &Path, target: &Path) -> io::Result<usize> {
    if !source.exists() || is_same_place(source, target) {
        return Ok(0);
    }
    if source.is_dir() {
        return fs::read_dir(source)?.map(|entry| entry.and_then(|e| refresh_one(&e.path(), &target.join(e.file_name())))).sum();
    }
    let new = fs::read(source)?;
    if fs::metadata(target).is_ok_and(|m| m.len() == new.len() as u64) && fs::read(target)? == new {
        return Ok(0);
    }
    fsutil::write_atomic(target, &new)?;
    Ok(1)
}

fn is_same_place(a: &Path, b: &Path) -> bool {
    matches!((fs::canonicalize(a), fs::canonicalize(b)), (Ok(a), Ok(b)) if a == b)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_new_or_changed_file_is_copied_and_others_stay() {
        let dir = fsutil::TestDir::new("beside");
        let (package, game) = (dir.join("package"), dir.join("game"));
        fs::create_dir_all(package.join("in")).unwrap();
        fs::write(package.join("lib"), "new").unwrap();
        fs::write(package.join("in/part"), "part").unwrap();
        fs::create_dir_all(&game).unwrap();
        fs::write(game.join("lib"), "old").unwrap();
        fs::write(game.join("own"), "own").unwrap();
        assert_eq!(refresh_one(&package, &game).unwrap(), 2);
        assert_eq!(fs::read(game.join("lib")).unwrap(), b"new");
        assert_eq!(fs::read(game.join("in/part")).unwrap(), b"part");
        assert_eq!(fs::read(game.join("own")).unwrap(), b"own");
        assert_eq!(refresh_one(&package, &game).unwrap(), 0);
        assert_eq!(refresh_one(&package, &package).unwrap(), 0);
        assert_eq!(refresh_one(&dir.join("none"), &game).unwrap(), 0);
    }
}
