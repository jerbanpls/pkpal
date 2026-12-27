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

/// At the start of the launcher: a swap that was cut off (power, a kill) is taken back, so that old and new files are not used together.
/// The program comes last, so once the old one is in the backup the new version is whole. Another launcher that is at it holds the marker.
pub fn recover(folder: &Path, program: &OsStr) -> Result<()> {
    let work = folder.join(WORK);
    let Ok(marker) = fs::File::options().write(true).open(work.join(MARKER)) else { return Ok(()) };
    if marker.try_lock().is_err() {
        return Ok(());
    }
    if !work.join("backup").join(program).is_file() {
        put_back(folder, &work)?;
        log::line("update", "an update that was cut off was taken back");
    }
    fs::remove_file(work.join(MARKER)).or_error("care.update.failed")
}

fn put_back(folder: &Path, work: &Path) -> Result<()> {
    let backup = work.join("backup");
    if !backup.is_dir() {
        return Ok(()); // nothing was moved yet
    }
    for rel in files(&backup).or_error("care.update.failed")? {
        let _ = fs::remove_file(folder.join(&rel));
        fs::rename(backup.join(&rel), folder.join(&rel)).or_error("care.update.failed")?;
    }
    Ok(())
}

/// An empty `.update/`, after putting back what a cut-off swap left in an older one.
pub fn begin(folder: &Path) -> Result<PathBuf> {
    let work = folder.join(WORK);
    if work.join(MARKER).is_file() {
        put_back(folder, &work)?;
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
    let said = work.join("tar.txt"); // a file: tar may have a line for every file, more than a pipe holds
    let errors = fs::File::create(&said).or_error("care.update.failed")?;
    let mut tar = platform::tar();
    // -m: the files get the time of now. An exFAT drive cannot take the package's times, and Windows' tar then fails at the end
    tar.current_dir(work).arg("-xmf").arg(name).arg("-C").arg("staged").stdin(Stdio::null()).stdout(Stdio::null()).stderr(errors);
    let mut tool = Tool::spawn(&mut tar, Priority::Low).or_error("care.update.failed")?;
    loop {
        job.check()?;
        match tool.child().try_wait().or_error("care.update.failed")? {
            Some(status) if status.success() => break,
            Some(status) => {
                let said = fs::read(&said).unwrap_or_default();
                let said = String::from_utf8_lossy(&said);
                let first = said.lines().next().unwrap_or("no reason given");
                return Err(Error::new("care.update.damaged").detail(format!("tar: {status}: {first} ({} lines)", said.lines().count())));
            }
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
pub fn swap(folder: &Path, staged: &Path, work: &Path, program: &OsStr, mover: &Mover, progress: &dyn Fn(usize, usize)) -> Result<()> {
    if !staged.join(program).is_file() {
        return Err(Error::new("care.update.damaged").detail(format!("no {} in the package", program.to_string_lossy())));
    }
    let mut new = files(staged).or_error("care.update.failed")?;
    new.retain(|rel| rel.components().next().is_some_and(|top| !KEEP.iter().chain([&WORK]).any(|k| top.as_os_str().eq_ignore_ascii_case(k))));
    new.sort_by_key(|rel| rel.as_os_str() == program);
    let backup = work.join("backup");
    let marker = work.join(MARKER);
    // the new files are on the disk before an old one goes
    for file in new.iter().filter_map(|rel| fs::File::options().write(true).open(staged.join(rel)).ok()) {
        file.sync_all().or_error("care.update.failed")?;
    }
    let held = fs::File::create(&marker).or_error("care.update.failed")?;
    let _ = held.try_lock(); // for `recover` in a second launcher; a drive without locks goes without
    // (where a file is now, where it was)
    let mut moved: Vec<(PathBuf, PathBuf)> = Vec::new();
    let mut step = |from: PathBuf, to: PathBuf| -> io::Result<()> {
        fs::create_dir_all(to.parent().unwrap_or(Path::new("")))?;
        mover(&from, &to)?;
        moved.push((to, from));
        Ok(())
    };
    let done = new.iter().enumerate().try_for_each(|(i, rel)| {
        progress(i, new.len());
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
        swap(&dir, &work.join("staged/p"), &work, "PKPal".as_ref(), &|a, b| fs::rename(a, b), &|_, _| ()).unwrap();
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
            let failed = swap(&dir, &work.join("staged/p"), &work, "PKPal".as_ref(), &mover, &|_, _| ()).unwrap_err();
            assert_eq!(failed.key, "care.update.failed");
            end(&dir);
            assert_eq!(read(&dir), OLD.map(|(a, b)| (a.to_string(), b.to_string())), "failed at {fail_at}");
        }
    }

    #[test]
    fn a_swap_that_was_cut_off_is_taken_back_at_the_next_start() {
        for stop_at in 0..6 {
            let dir = crate::fsutil::TestDir::new("swap-cut");
            write(&dir, &OLD);
            let work = begin(&dir).unwrap();
            write(&work.join("staged/p"), &NEW);
            let n = Cell::new(0);
            // from there on nothing is moved any more, not back either: what a power cut leaves
            let mover = move |a: &Path, b: &Path| if n.replace(n.get() + 1) >= stop_at { Err(io::Error::other("no")) } else { fs::rename(a, b) };
            let done = swap(&dir, &work.join("staged/p"), &work, "PKPal".as_ref(), &mover, &|_, _| ());
            assert!(done.is_ok() == (stop_at >= 5));
            fs::write(work.join(MARKER), "").unwrap();
            if dir.join("PKPal").is_file() {
                recover(&dir, "PKPal".as_ref()).unwrap();
                let version = if stop_at >= 5 { "new" } else { "old" };
                let now = read(&dir);
                for file in ["PKPal", "tools/x.py"] {
                    assert!(now.contains(&(file.into(), version.into())), "{file} stopped at {stop_at}: {now:?}");
                }
                assert!(!work.join(MARKER).exists());
            }
        }
    }

    #[test]
    fn a_package_without_the_program_changes_nothing() {
        let dir = crate::fsutil::TestDir::new("swap-none");
        write(&dir, &OLD);
        let work = begin(&dir).unwrap();
        write(&work.join("staged/p"), &[("tools/x.py", "new")]);
        assert!(swap(&dir, &work.join("staged/p"), &work, "PKPal".as_ref(), &|a, b| fs::rename(a, b), &|_, _| ()).is_err());
        assert_eq!(read(&dir).len(), 4);
    }
}
