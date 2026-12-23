// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
//! The one place that puts another save in the live one's place (restore and import). The new folder is staged beside it, then
//! everything old is renamed away and the new one renamed in; any failure puts the old one back.

use crate::fsutil;
use std::fs;
use std::io;
use std::path::{Path, PathBuf};

/// Copies a folder and puts every file on the disk before it is renamed into place.
pub(super) fn stage(from: &Path, to: &Path) -> io::Result<u64> {
    fs::create_dir_all(to)?;
    let mut files = 0;
    for entry in fs::read_dir(from)? {
        let entry = entry?;
        let (source, target) = (entry.path(), to.join(entry.file_name()));
        if source.is_dir() {
            files += stage(&source, &target)?;
        } else {
            fs::copy(&source, &target)?;
            // a copy that may only be read (from a read-only drive) cannot be opened to be flushed
            if let Ok(file) = fs::File::options().write(true).open(&target) {
                file.sync_all()?;
            }
            files += 1;
        }
    }
    Ok(files)
}

/// What an unfinished or killed game left beside the save: an old commit must not be applied over the new one.
fn leftovers(account: &Path, key: &str) -> io::Result<Vec<PathBuf>> {
    let mut found = Vec::new();
    for entry in fs::read_dir(account)? {
        let entry = entry?;
        let name = entry.file_name().to_string_lossy().into_owned();
        let rest = name.strip_prefix(key).and_then(|r| r.strip_prefix('.'));
        if rest.is_some_and(|r| r == "commit" || r.starts_with("journal.") || r.starts_with("work.")) {
            found.push(entry.path());
        }
    }
    Ok(found)
}

fn put_back(moved: &[(PathBuf, PathBuf)]) {
    for (from, to) in moved.iter().rev() {
        if let Err(e) = fs::rename(to, from) {
            crate::log::line("save", &format!("could not move {} back from {}: {e}", from.display(), to.display()));
        }
    }
}

/// Makes `staged` the account save `key`. The old folder and the commit leftovers are moved into `aside` (made here), which is
/// left there; the caller decides whether to remove it. `meta`: the new `.meta`, None keeps the present one. Returns whether
/// commit leftovers were among what was moved. On an error everything is as before and `staged` is gone.
pub(super) fn swap(save_dir: &Path, key: &str, staged: &Path, meta: Option<&[u8]>, aside: &Path) -> io::Result<bool> {
    let account = save_dir.join("account");
    let live = account.join(key);
    let meta_file = account.join(format!("{key}.meta"));
    let mut moved: Vec<(PathBuf, PathBuf)> = Vec::new();
    let mut had_leftovers = false;
    let done = (|| -> io::Result<()> {
        let mut old = leftovers(&account, key)?;
        had_leftovers = !old.is_empty();
        if live.symlink_metadata().is_ok() {
            old.push(live.clone());
        }
        if !old.is_empty() {
            fs::create_dir_all(aside)?;
            for from in old {
                let to = aside.join(from.file_name().unwrap_or_default());
                fs::rename(&from, &to)?;
                moved.push((from, to));
            }
            if meta_file.is_file() {
                fs::copy(&meta_file, aside.join(format!("{key}.meta")))?;
            }
        }
        fs::rename(staged, &live)?;
        if let Some(text) = meta {
            if let Err(e) = fsutil::write_atomic(&meta_file, text) {
                fs::rename(&live, staged)?;
                return Err(e);
            }
        }
        Ok(())
    })();
    match done {
        Ok(()) => Ok(had_leftovers),
        Err(e) => {
            put_back(&moved);
            let _ = fs::remove_dir_all(staged);
            Err(e)
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::fsutil::TestDir;

    fn files(d: &Path) -> (PathBuf, PathBuf) {
        let account = d.join("save/account");
        fsutil::write_atomic(&account.join("k/G00/a"), b"old").unwrap();
        fsutil::write_atomic(&account.join("k.commit"), b"marker").unwrap();
        fsutil::write_atomic(&account.join("new/G00/a"), b"new").unwrap();
        (d.join("save"), account)
    }

    #[test]
    fn a_failure_at_the_meta_puts_the_old_save_and_its_leftovers_back() {
        let d = TestDir::new("swap-meta");
        let (save, account) = files(&d);
        fs::create_dir(account.join("k.meta")).unwrap(); // a folder is in the way of the .meta
        assert!(swap(&save, "k", &account.join("new"), Some(b"m"), &save.join("aside")).is_err());
        assert_eq!(fs::read(account.join("k/G00/a")).unwrap(), b"old");
        assert_eq!(fs::read(account.join("k.commit")).unwrap(), b"marker");
        assert!(!account.join("new").exists());
    }

    #[test]
    fn a_failure_before_the_new_save_is_in_leaves_the_old_one() {
        let d = TestDir::new("swap-missing");
        let (save, account) = files(&d);
        assert!(swap(&save, "k", &account.join("not there"), None, &save.join("aside")).is_err());
        assert_eq!(fs::read(account.join("k/G00/a")).unwrap(), b"old");
        std::fs::write(save.join("a file"), b"").unwrap(); // nothing can be moved below a file
        assert!(swap(&save, "k", &account.join("new"), None, &save.join("a file/aside")).is_err());
        assert_eq!(fs::read(account.join("k/G00/a")).unwrap(), b"old");
        assert_eq!(fs::read(account.join("k.commit")).unwrap(), b"marker");
    }
}
