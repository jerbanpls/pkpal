// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
//! File helpers several modules share.

use std::fs::{self, File};
use std::io::{self, Write};
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicU32, Ordering};

/// UTC now as `yyyymmdd-hhmmss`, the part of a copy's name that says when it was made.
pub fn file_stamp() -> String {
    crate::timefmt::compact(crate::timefmt::now())
}

/// A name beside `path` that no other call gets, in this program or another.
pub fn temp_beside(path: &Path) -> PathBuf {
    static COUNT: AtomicU32 = AtomicU32::new(0);
    let mut name = path.file_name().unwrap_or_default().to_os_string();
    name.push(format!(".{}-{}.tmp", std::process::id(), COUNT.fetch_add(1, Ordering::Relaxed)));
    path.with_file_name(name)
}

/// Writes the whole file or leaves the old one: the data goes to the disk under another name first. Missing folders are made; a link
/// stays a link and the file it leads to is replaced.
pub fn write_atomic(path: &Path, data: &[u8]) -> io::Result<()> {
    let path = &fs::canonicalize(path).unwrap_or_else(|_| path.to_path_buf());
    if let Some(folder) = path.parent() {
        fs::create_dir_all(folder)?;
    }
    let temp = temp_beside(path);
    let written = File::create(&temp).and_then(|mut f| f.write_all(data).and_then(|()| f.sync_all()));
    written.and_then(|()| fs::rename(&temp, path)).inspect_err(|_| {
        let _ = fs::remove_file(&temp);
    })
}

/// The bytes of every file below `dir`; links are not followed, and what cannot be read counts nothing.
pub fn folder_size(dir: &Path) -> u64 {
    let entries = fs::read_dir(dir).into_iter().flatten().flatten();
    entries.map(|e| e.metadata().map_or(0, |m| if m.is_dir() { folder_size(&e.path()) } else { m.len() })).sum()
}

/// Copies a folder and all in it; stops at the first file that cannot be copied. `to` must not lie in `from`.
pub fn copy_tree(from: &Path, to: &Path) -> io::Result<()> {
    fs::create_dir_all(to)?;
    for entry in fs::read_dir(from)? {
        let entry = entry?;
        let (source, target) = (entry.path(), to.join(entry.file_name()));
        if source.is_dir() {
            copy_tree(&source, &target)?;
        } else {
            fs::copy(&source, &target)?;
        }
    }
    Ok(())
}

/// A folder for one test, gone at its end.
#[cfg(test)]
pub struct TestDir(PathBuf);

#[cfg(test)]
impl TestDir {
    pub fn new(name: &str) -> TestDir {
        let dir = temp_beside(&std::env::temp_dir().join(format!("pkpal-test-{name}")));
        fs::create_dir_all(&dir).unwrap();
        TestDir(dir)
    }
}

#[cfg(test)]
impl std::ops::Deref for TestDir {
    type Target = Path;
    fn deref(&self) -> &Path {
        &self.0
    }
}

#[cfg(test)]
impl Drop for TestDir {
    fn drop(&mut self) {
        let _ = fs::remove_dir_all(&self.0);
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_write_replaces_the_file_and_leaves_nothing_beside_it() {
        let dir = TestDir::new("write");
        let file = dir.join("deep/er/a.txt");
        write_atomic(&file, b"one").unwrap();
        write_atomic(&file, b"two").unwrap();
        assert_eq!(fs::read(&file).unwrap(), b"two");
        assert_eq!(fs::read_dir(file.parent().unwrap()).unwrap().count(), 1);
    }

    #[test]
    fn a_failed_write_keeps_the_old_file() {
        let dir = TestDir::new("keep");
        fs::create_dir(dir.join("a")).unwrap(); // a folder is in the way
        assert!(write_atomic(&dir.join("a"), b"x").is_err());
        assert_eq!(fs::read_dir(&*dir).unwrap().count(), 1);
    }

    #[test]
    fn a_tree_is_copied_whole() {
        let dir = TestDir::new("copy");
        write_atomic(&dir.join("a/b/c.bin"), &[1, 2, 3]).unwrap();
        copy_tree(&dir.join("a"), &dir.join("z")).unwrap();
        assert_eq!(fs::read(dir.join("z/b/c.bin")).unwrap(), [1, 2, 3]);
    }
}
