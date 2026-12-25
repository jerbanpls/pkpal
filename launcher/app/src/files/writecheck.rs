// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
//! Can the launcher write into a folder? Asked before anything long begins.

use crate::{fsutil, Error, Result};
use std::io::{ErrorKind, Write};
use std::path::Path;

/// Folders in the game folder that Set up also fills. They are tried when they exist.
const SUBFOLDERS: [&str; 4] = ["build", "shader_cache", "shader_cache/spirv", "nup_dump"];

/// Err names the folder and what the player can do. A folder that is not there yet is made; nothing else stays behind.
pub fn check(folder: &Path) -> Result<()> {
    std::fs::create_dir_all(folder).map_err(|e| why(folder, e))?;
    try_in(folder)?;
    for sub in SUBFOLDERS.iter().map(|s| folder.join(s)).filter(|s| s.is_dir()) {
        try_in(&sub)?;
    }
    Ok(())
}

fn try_in(folder: &Path) -> Result<()> {
    let file = fsutil::temp_beside(&folder.join("pkpal-write-test"));
    let written = std::fs::File::create_new(&file).and_then(|mut f| f.write_all(b"test").and_then(|()| f.sync_all()));
    let removed = std::fs::remove_file(&file);
    written.and(removed).map_err(|e| why(folder, e))
}

pub(super) fn why(folder: &Path, error: std::io::Error) -> Error {
    let key = match error.kind() {
        ErrorKind::PermissionDenied => "files.no_permission",
        ErrorKind::ReadOnlyFilesystem => "files.write_protected",
        ErrorKind::StorageFull | ErrorKind::QuotaExceeded => "files.full",
        _ => "files.cannot_write",
    };
    Error::new(key).with("folder", folder.display()).detail(error)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_new_folder_is_made_and_left_empty() {
        let dir = fsutil::TestDir::new("writecheck");
        check(&dir.join("game")).unwrap();
        assert_eq!(std::fs::read_dir(dir.join("game")).unwrap().count(), 0);
        std::fs::write(dir.join("file"), b"").unwrap();
        assert_eq!(check(&dir.join("file")).unwrap_err().key, "files.cannot_write");
    }
}
