// SPDX-License-Identifier: GPL-3.0-or-later
// From Recompia's launcher (GPL-3.0-or-later): the swap with a backup and the names no update touches.
//! Puts an unpacked package over the program's folder. Each file it replaces goes to `.update/backup/` first; a step that fails runs
//! the others backwards. Files the package does not hold are not looked at, and the player's own are skipped even if a package had
//! them. The program itself comes last.

use crate::jobs::Job;
use crate::platform::{self, Priority, Tool};
use crate::{log, Error, Explain, Result};
use std::ffi::OsStr;
use std::fs;
use std::io;
use std::path::{Path, PathBuf};
use std::process::Stdio;

const WORK: &str = ".update";
/// In `.update/` while files move; found by a later update, the backup goes back first.
const MARKER: &str = "applying";
/// The player's own, at the top of the folder.
const KEEP: [&str; 11] = [
    "save", "save-backups", "rollback-backups", "reset-backup", "pkp.ini", "controls.ini", "profiles.json", "profiles", "shader_cache",
    "build", "nup_dump",
];

pub type Mover = dyn Fn(&Path, &Path) -> io::Result<()>;

/// An empty `.update/`, after putting back what a cut-off swap left in an older one.
pub fn begin(folder: &Path) -> Result<PathBuf> {
    let work = folder.join(WORK);
    if work.join(MARKER).is_file() {
        let backup = work.join("backup");
        for rel in files(&backup).or_error("care.update.failed")? {
            let _ = fs::remove_file(folder.join(&rel));
            fs::rename(backup.join(&rel), folder.join(&rel)).or_error("care.update.failed")?;
        }
    }
    end_all(&work);
    fs::create_dir_all(&work).or_error("care.update.failed")?;
    Ok(work)
}

/// Removes the download and the backup, unless a swap could not be undone. On Windows the old program still runs: it goes next time.
pub fn end(folder: &Path) {
    let work = folder.join(WORK);
    if !work.join(MARKER).is_file() {
        end_all(&work);
    }
}

fn end_all(work: &Path) {
    let _ = fs::remove_dir_all(work);
}

/// Unpacks with the system's tar and returns the package's one top folder.
pub fn unpack(job: &Job, package: &Path, work: &Path) -> Result<PathBuf> {
    let out = work.join("staged");
    fs::create_dir(&out).or_error("care.update.failed")?;
    // names relative to `work`: Windows' tar cannot open every path
    let name = package.file_name().unwrap_or_default();
    let mut tar = platform::tar();
    tar.current_dir(work).arg("-xf").arg(name).arg("-C").arg("staged").stdin(Stdio::null()).stdout(Stdio::null()).stderr(Stdio::null());
    let mut tool = Tool::spawn(&mut tar, Priority::Low).or_error("care.update.failed")?;
    loop {
        job.check()?;
        match tool.child().try_wait().or_error("care.update.failed")? {
            Some(status) if status.success() => break,
            Some(status) => return Err(Error::new("care.update.damaged").detail(format!("tar: {status}"))),
            None => std::thread::sleep(std::time::Duration::from_millis(100)),
        }
    }
    let top: Vec<PathBuf> = fs::read_dir(&out).or_error("care.update.failed")?.flatten().map(|e| e.path()).collect();
    match top.as_slice() {
        [one] if one.is_dir() => Ok(one.clone()),
        _ => Err(Error::new("care.update.damaged").detail("not one folder in the package")),
    }
}

/// Every file below `root`, relative to it. A link counts as a file.
fn files(root: &Path) -> io::Result<Vec<PathBuf>> {
    let mut out = Vec::new();
    let mut folders = vec![root.to_path_buf()];
    while let Some(folder) = folders.pop() {
        for entry in fs::read_dir(folder)? {
            let entry = entry?;
            if entry.file_type()?.is_dir() {
                folders.push(entry.path());
            } else {
                out.extend(entry.path().strip_prefix(root).map(Path::to_path_buf));
            }
        }
    }
    out.sort();
    Ok(out)
}

/// `program`: the file name of the running launcher, which the package must hold. `mover`: the rename, so that a test can fail it.
pub fn swap(folder: &Path, staged: &Path, work: &Path, program: &OsStr, mover: &Mover) -> Result<()> {
    if !staged.join(program).is_file() {
        return Err(Error::new("care.update.damaged").detail(format!("no {} in the package", program.to_string_lossy())));
    }
    let mut new = files(staged).or_error("care.update.failed")?;
    new.retain(|rel| rel.components().next().is_some_and(|top| !KEEP.iter().chain([&WORK]).any(|k| top.as_os_str().eq_ignore_ascii_case(k))));
    new.sort_by_key(|rel| rel.as_os_str() == program);
    let backup = work.join("backup");
    let marker = work.join(MARKER);
    fs::write(&marker, "").or_error("care.update.failed")?;
    // (where a file is now, where it was)
    let mut moved: Vec<(PathBuf, PathBuf)> = Vec::new();
    let mut step = |from: PathBuf, to: PathBuf| -> io::Result<()> {
        fs::create_dir_all(to.parent().unwrap_or(Path::new("")))?;
        mover(&from, &to)?;
        moved.push((to, from));
        Ok(())
    };
    let done = new.iter().try_for_each(|rel| {
        let target = folder.join(rel);
        if target.symlink_metadata().is_ok() {
            step(target.clone(), backup.join(rel))?;
        }
        step(staged.join(rel), target)
    });
    let Err(e) = done else {
        let _ = fs::remove_file(marker);
        return Ok(());
    };
    let mut stuck = 0;
    for (now, was) in moved.into_iter().rev() {
        if let Err(back) = mover(&now, &was) {
            stuck += 1;
            log::line("update", &format!("could not put {} back: {back}", was.display()));
        }
    }
    if stuck == 0 {
        let _ = fs::remove_file(marker);
    }
    Err(Error::new("care.update.failed").detail(e))
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::cell::Cell;

    fn write(root: &Path, files: &[(&str, &str)]) {
        for (name, text) in files {
            crate::fsutil::write_atomic(&root.join(name), text.as_bytes()).unwrap();
        }
    }

    fn read(root: &Path) -> Vec<(String, String)> {
        let all = files(root).unwrap().into_iter().filter(|p| !p.starts_with(WORK));
        all.map(|p| (p.to_string_lossy().replace('\\', "/"), fs::read_to_string(root.join(p)).unwrap())).collect()
    }

    const OLD: [(&str, &str); 4] = [("PKPal", "old"), ("pkp.ini", "mine"), ("save/a", "s"), ("tools/x.py", "old")];
    const NEW: [(&str, &str); 4] = [("PKPal", "new"), ("pkp.ini", "theirs"), ("tools/x.py", "new"), ("tools/y.py", "new")];

    #[test]
    fn a_swap_takes_the_new_files_and_leaves_the_players_own() {
        let dir = crate::fsutil::TestDir::new("swap");
        write(&dir, &OLD);
        let work = begin(&dir).unwrap();
        write(&work.join("staged/p"), &NEW);
        swap(&dir, &work.join("staged/p"), &work, "PKPal".as_ref(), &|a, b| fs::rename(a, b)).unwrap();
        end(&dir);
        let want = [("PKPal", "new"), ("pkp.ini", "mine"), ("save/a", "s"), ("tools/x.py", "new"), ("tools/y.py", "new")];
        assert_eq!(read(&dir), want.map(|(a, b)| (a.to_string(), b.to_string())));
        assert!(!dir.join(WORK).exists());
    }

    #[test]
    fn a_step_that_fails_brings_the_old_files_back() {
        for fail_at in 0..5 {
            let dir = crate::fsutil::TestDir::new("swap-fail");
            write(&dir, &OLD);
            let work = begin(&dir).unwrap();
            write(&work.join("staged/p"), &NEW);
            let n = Cell::new(0);
            let mover = move |a: &Path, b: &Path| if n.replace(n.get() + 1) == fail_at { Err(io::Error::other("no")) } else { fs::rename(a, b) };
            let failed = swap(&dir, &work.join("staged/p"), &work, "PKPal".as_ref(), &mover).unwrap_err();
            assert_eq!(failed.key, "care.update.failed");
            end(&dir);
            assert_eq!(read(&dir), OLD.map(|(a, b)| (a.to_string(), b.to_string())), "failed at {fail_at}");
        }
    }

    #[test]
    fn a_package_without_the_program_changes_nothing() {
        let dir = crate::fsutil::TestDir::new("swap-none");
        write(&dir, &OLD);
        let work = begin(&dir).unwrap();
        write(&work.join("staged/p"), &[("tools/x.py", "new")]);
        assert!(swap(&dir, &work.join("staged/p"), &work, "PKPal".as_ref(), &|a, b| fs::rename(a, b)).is_err());
        assert_eq!(read(&dir).len(), 4);
    }
}
