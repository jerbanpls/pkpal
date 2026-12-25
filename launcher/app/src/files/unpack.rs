// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
//! From a package to game files in the game folder, laid out like a dump folder (dump.rs).
//!
//! What can go wrong is found early: the program files are small and are written first, and only when one of them is the wanted
//! game version and the drive has room do the gigabytes of game data follow. A file is written under a temporary name and gets its
//! own only when its length and SHA-256 are right.
//!
//! Two marker files say what the folder is: `.unpacking` while it is being filled, `.nup_done` (with the package's stamp) when it
//! is whole. A folder with neither is not ours and is never cleared. A whole unpacked game stays until the new one is whole.

use super::package::{cannot, Package, Program, CANCELLED};
use super::{dump, nup, nx, writecheck};
use crate::jobs::Job;
use crate::platform::this_pc;
use crate::{fsutil, paths, Error, Result};
use sha2::{Digest, Sha256};
use std::cmp::Reverse;
use std::collections::BTreeMap;
use std::fmt;
use std::fs::{self, File};
use std::io::{self, ErrorKind, Read, Seek, Write};
use std::path::{Path, PathBuf};

const GB: u64 = 1 << 30;
/// Free space that must be left after the unpack, for the game build, which comes next, and for the system. Chosen, not measured.
const RESERVE_BYTES: u64 = 8 * GB;

/// What stops an unpack: a sentence of our own, or the words of the format readers and the system.
pub(crate) enum Failure {
    Say(Error),
    Words(String),
}

/// The drive refused, not the package: the player hears which folder and what to do.
fn refused(path: &Path) -> impl Fn(io::Error) -> Failure + '_ {
    move |e| Failure::Say(writecheck::why(path.parent().unwrap_or(path), e))
}

impl From<String> for Failure {
    fn from(words: String) -> Failure {
        Failure::Words(words)
    }
}

impl From<Failure> for Error {
    fn from(f: Failure) -> Error {
        match f {
            Failure::Say(e) => e,
            Failure::Words(w) if w == CANCELLED => Error::stopped(),
            Failure::Words(w) => Error::new("files.damaged").detail(w),
        }
    }
}

/// Unpacks a package into `<game_dir>/nup_dump` and returns that folder; a folder of game files is checked and returned as it is. An
/// earlier unpacked game is replaced only when the new one is whole. The caller keeps the result as `Config::dump_dir`.
/// `job`: calls `progress` in bytes and ends within a second of Pause; what was half unpacked goes.
pub fn import(job: &Job, game_dir: &Path, source: &Path) -> Result<PathBuf> {
    if source.is_dir() {
        super::scan::check(source)?;
        return Ok(source.to_path_buf());
    }
    writecheck::check(game_dir)?;
    job.check()?;
    let mut package = open(source)?;
    let builds: Option<Vec<String>> = dump::supported().map(|b| b.into_iter().map(|b| b.main_build_id).collect());
    let out = game_dir.join(paths::DUMP_DIR);
    let mut progress = |done, total, name: &str| job.progress(done, total, name);
    let cancel = || job.stopping();
    // files that went missing or broke later: unpacked again, whatever the stamp says
    if Target(out.clone()).holds(&package.stamp()) && dump::scan(&out.to_string_lossy()).chosen.is_none() {
        Target(out.clone()).spoil()?;
    }
    let whole = out.join(Target::DONE).is_file() && !Target(out.clone()).holds(&package.stamp());
    let target = if whole { out.with_extension("new") } else { out.clone() };
    let done = run(package.as_mut(), &target, &mut progress, &cancel, builds.as_deref(), &this_pc::free_space);
    if let Err(e) = done {
        if target.join(Target::UNPACKING).is_file() {
            let _ = Target(target).remove();
        }
        return Err(e.into());
    }
    if whole {
        swap(&target, &out)?;
    }
    Ok(out)
}

/// The whole new folder takes the old one's place.
fn swap(new: &Path, out: &Path) -> std::result::Result<(), Failure> {
    let failed = |e: io::Error| Failure::Say(Error::new("files.cannot_write").with("folder", out.display()).detail(e));
    let old = Target(out.with_extension("old"));
    old.remove()?; // the rest of an earlier one
    fs::rename(out, &old.0).map_err(failed)?;
    fs::rename(new, out).map_err(|e| {
        let _ = fs::rename(&old.0, out);
        failed(e)
    })?;
    let _ = old.remove(); // what a virus scanner still holds open goes the next time
    Ok(())
}

/// Puts an add-on (.nsp) beside the unpacked game. For now it may answer that add-ons come inside the package.
pub fn import_add_on(_job: &Job, _game_dir: &Path, _source: &Path) -> Result<()> {
    Err(Error::new("files.add_on_inside"))
}

/// The reader for a package, by its first bytes. When they say nothing the file name decides, and that reader tells what is wrong.
pub(crate) fn open(path: &Path) -> Result<Box<dyn Package>> {
    let read = |e: io::Error| Error::new("files.cannot_read").with("file", path.display()).detail(e);
    let mut file = File::open(path).map_err(read)?;
    let mut magic = Vec::new();
    (&mut file).take(4).read_to_end(&mut magic).and_then(|_| file.rewind()).map_err(read)?;
    let is_nx = match magic.as_slice() {
        nx::MAGIC => true,
        nup::MAGIC => false,
        _ if path.extension().is_some_and(|e| e.eq_ignore_ascii_case("nx")) => true,
        _ if path.extension().is_some_and(|e| e.eq_ignore_ascii_case("nup")) => false,
        _ => return Err(Error::new("files.none")),
    };
    let package: std::result::Result<Box<dyn Package>, String> =
        if is_nx { nx::open(file).map(|p| Box::new(p) as _) } else { nup::open(file).map(|p| Box::new(p) as _) };
    package.map_err(|e| Error::new("files.damaged").detail(e))
}

/// `want_builds`: the main build ids that are accepted (None: any). `free`: the free bytes on a folder's drive, None when unknown.
pub(crate) fn run(
    package: &mut dyn Package,
    out: &Path,
    progress: &mut dyn FnMut(u64, u64, &str),
    cancel: &dyn Fn() -> bool,
    want_builds: Option<&[String]>,
    free: &dyn Fn(&Path) -> Option<u64>,
) -> std::result::Result<PathBuf, Failure> {
    let stamp = package.stamp();
    let target = Target(out.into());
    let add_on_target = Target(out.join("aoc"));
    let mut copier = Copier { package, progress, cancel, done: 0, total: 0 };

    let unpacked = target.holds(&stamp);
    if unpacked && add_on_target.holds(&stamp) {
        return Ok(target.0);
    }
    let mut trees = Vec::new();
    if !unpacked {
        let programs = programs_of(copier.package)?;
        target.claim()?;
        let game = choose(copier.write_programs(&target, programs)?, want_builds)?;
        trees.push(game_data(copier.package, &game)?);
    }
    trees.extend(add_ons(copier.package, &add_on_target)?);
    copier.expect(&trees);
    if !unpacked {
        target.check_room(copier.total, free)?;
    }
    for tree in &trees {
        copier.write_tree(tree)?;
    }
    add_on_target.finish(&stamp)?;
    if !unpacked {
        target.finish(&stamp)?;
    }
    copier.report("");
    Ok(target.0)
}

/// Files of the package that belong into one folder.
struct Tree {
    dir: PathBuf,
    files: BTreeMap<String, usize>,
}

/// A program whose ExeFS is written, so that its build id could be read.
struct Candidate {
    program: Program,
    dir: PathBuf,
    build: Option<String>,
}

impl fmt::Display for Candidate {
    fn fmt(&self, f: &mut fmt::Formatter) -> fmt::Result {
        match self.program {
            Program { update: true, version, .. } => write!(f, "update {version}")?,
            _ => write!(f, "base game")?,
        }
        write!(f, " (build {})", self.build.as_deref().unwrap_or("none"))
    }
}

/// The newest update first, the base game last.
pub(crate) fn programs_of(package: &dyn Package) -> std::result::Result<Vec<Program>, Failure> {
    let mut programs = package.programs();
    if programs.is_empty() {
        return Err(Failure::Say(Error::new("files.other_game").detail(format!("no base game or update in this {}", package.label()))));
    }
    programs.sort_by_key(|p| (!p.update, Reverse(p.version)));
    // two of one version would be written into one folder
    programs.dedup_by_key(|p| (p.update, p.version));
    Ok(programs)
}

/// The first candidate the launcher supports.
fn choose(mut candidates: Vec<Candidate>, want: Option<&[String]>) -> std::result::Result<Candidate, Failure> {
    let accepted = |c: &Candidate| want.is_none_or(|want| c.build.as_ref().is_some_and(|build| want.contains(build)));
    if let Some(i) = candidates.iter().position(accepted) {
        return Ok(candidates.swap_remove(i));
    }
    let older = candidates.iter().any(|c| c.build.as_deref().is_some_and(dump::is_older));
    let held = candidates.iter().map(Candidate::to_string).collect::<Vec<_>>().join(", ");
    let key = if older { "files.older" } else { "files.other_game" };
    Err(Failure::Say(Error::new(key).detail(format!("wanted {}; the package holds {held}", want.unwrap_or_default().join(" or ")))))
}

fn game_data(package: &dyn Package, game: &Candidate) -> std::result::Result<Tree, String> {
    let files = package.romfs(&game.program)?;
    if files.is_empty() {
        return Err(format!("The game program in this {} has no RomFS (game data).", package.label()));
    }
    Ok(Tree { dir: game.dir.join("romfs"), files })
}

fn add_ons(package: &dyn Package, target: &Target) -> std::result::Result<Vec<Tree>, String> {
    let tree = |(id, files): (u64, Vec<_>)| Tree { dir: target.0.join(format!("{id:016X}/romfs")), files: files.into_iter().collect() };
    Ok(package.add_ons()?.into_iter().map(tree).collect())
}

/// A folder that is filled from a package, and the markers that say how far that is.
struct Target(PathBuf);

impl Target {
    const DONE: &'static str = ".nup_done";
    const UNPACKING: &'static str = ".unpacking";

    fn holds(&self, stamp: &str) -> bool {
        fs::read_to_string(self.0.join(Self::DONE)).is_ok_and(|text| text.trim() == stamp)
    }

    /// Makes it an empty folder that is marked as being filled. What is in it is only removed when the launcher unpacked it.
    /// The new marker comes first and the old one goes next, so a stop at any moment leaves a folder that is ours and not whole.
    fn claim(&self) -> std::result::Result<(), Failure> {
        let old = self.entries()?;
        let is_marker = |name: &Path| name.ends_with(Self::DONE) || name.ends_with(Self::UNPACKING);
        if !old.is_empty() && !old.iter().any(|path| is_marker(path) && path.is_file()) {
            return Err(self.foreign());
        }
        make_dir(&self.0)?;
        self.mark(Self::UNPACKING, "")?;
        self.unmark(Self::DONE)?;
        for path in old.iter().filter(|path| !is_marker(path)) {
            // a link is removed, not what it leads to
            let is_dir = path.symlink_metadata().is_ok_and(|m| m.is_dir());
            if is_dir { fs::remove_dir_all(path) } else { fs::remove_file(path) }.map_err(refused(path))?;
        }
        Ok(())
    }

    /// Removes the folder if the launcher unpacked it. The marker goes last: what stays behind after an error is still known as ours.
    fn remove(&self) -> std::result::Result<(), Failure> {
        if self.0.exists() {
            self.claim()?;
            fs::remove_dir_all(&self.0).map_err(refused(&self.0))?;
        }
        Ok(())
    }

    fn entries(&self) -> std::result::Result<Vec<PathBuf>, Failure> {
        let listed = fs::read_dir(&self.0).and_then(|entries| entries.map(|e| Ok(e?.path())).collect());
        match listed {
            Err(e) if e.kind() == ErrorKind::NotFound => Ok(Vec::new()),
            Err(e) if e.kind() == ErrorKind::NotADirectory => Err(self.foreign()),
            listed => Ok(listed.map_err(cannot("read", self.0.display()))?),
        }
    }

    fn foreign(&self) -> Failure {
        Failure::Say(Error::new("files.foreign").with("folder", self.0.display()))
    }

    fn check_room(&self, unpacked: u64, free: &dyn Fn(&Path) -> Option<u64>) -> std::result::Result<(), Failure> {
        let need = unpacked.saturating_add(RESERVE_BYTES);
        let Some(free) = free(&self.0).filter(|&free| free < need) else { return Ok(()) };
        let (need, free) = (need.div_ceil(GB), free / GB);
        Err(Failure::Say(Error::new("files.no_room").with("needed", need).with("free", free).with("folder", self.0.display())))
    }

    fn finish(&self, stamp: &str) -> std::result::Result<(), Failure> {
        make_dir(&self.0)?;
        self.mark(Self::DONE, stamp)?;
        self.unmark(Self::UNPACKING)
    }

    fn mark(&self, marker: &str, text: &str) -> std::result::Result<(), Failure> {
        let path = self.0.join(marker);
        fsutil::write_atomic(&path, text.as_bytes()).map_err(refused(&path))
    }

    /// What the stamp promises is no longer there: the next unpack starts over.
    fn spoil(&self) -> std::result::Result<(), Failure> {
        self.mark(Self::UNPACKING, "")?;
        self.unmark(Self::DONE)
    }

    fn unmark(&self, marker: &str) -> std::result::Result<(), Failure> {
        let path = self.0.join(marker);
        match fs::remove_file(&path) {
            Err(e) if e.kind() != ErrorKind::NotFound => Err(refused(&path)(e)),
            _ => Ok(()),
        }
    }
}

fn make_dir(dir: &Path) -> std::result::Result<(), Failure> {
    fs::create_dir_all(dir).map_err(refused(dir))
}

/// Takes files out of the package and tells how far it is.
struct Copier<'a> {
    package: &'a mut dyn Package,
    progress: &'a mut dyn FnMut(u64, u64, &str),
    cancel: &'a dyn Fn() -> bool,
    done: u64,
    total: u64,
}

impl Copier<'_> {
    /// Counts from the start again, up to the size of `trees`.
    fn expect(&mut self, trees: &[Tree]) {
        let files = trees.iter().flat_map(|tree| tree.files.values());
        self.total = files.fold(0, |sum, &file| self.package.size(file).saturating_add(sum));
        self.done = 0;
    }

    fn report(&mut self, name: &str) {
        (self.progress)(self.done, self.total, name);
    }

    fn write_programs(&mut self, target: &Target, programs: Vec<Program>) -> std::result::Result<Vec<Candidate>, Failure> {
        let mut written = Vec::with_capacity(programs.len());
        for program in programs {
            let dir = target.0.join(if program.update { format!("updates/{}", program.version) } else { "base".into() });
            let exefs = Tree { dir: dir.join("exefs"), files: self.package.exefs(&program)?.into_iter().collect() };
            self.write_tree(&exefs)?;
            written.push(Candidate { program, build: dump::main_build_id(&exefs.dir.join("main")), dir });
        }
        Ok(written)
    }

    fn write_tree(&mut self, tree: &Tree) -> std::result::Result<(), Failure> {
        make_dir(&tree.dir)?;
        let mut made = tree.dir.clone();
        for (name, &file) in &tree.files {
            if (self.cancel)() {
                return Err(CANCELLED.to_string().into());
            }
            self.report(name);
            let path = tree.dir.join(name);
            if let Some(parent) = path.parent().filter(|&parent| parent != made) {
                make_dir(parent)?;
                made = parent.into();
            }
            self.write_file(path, name, file)?;
            self.done = self.done.saturating_add(self.package.size(file));
        }
        Ok(())
    }

    fn write_file(&mut self, path: PathBuf, name: &str, file: usize) -> std::result::Result<(), Failure> {
        let mut part = PartFile::create(path)?;
        let read = self.package.read(file, name, &mut part, self.cancel);
        if let Some(e) = part.failed.take() {
            return Err(refused(&part.path)(e));
        }
        read?;
        if part.length != self.package.size(file) || part.sha256() != self.package.sha256(file) {
            return Err(format!("{name} does not match its checksum: the {} is damaged. Download or make it again.", self.package.label()).into());
        }
        part.keep()
    }
}

/// A file that is being written as `<path>.part`, counted and hashed on the way. Unless it is kept it goes away with this value.
struct PartFile {
    path: PathBuf,
    part: PathBuf,
    file: File,
    hash: Sha256,
    length: u64,
    /// Why the drive did not take a piece; the readers only pass on words.
    failed: Option<io::Error>,
    kept: bool,
}

impl PartFile {
    fn create(path: PathBuf) -> std::result::Result<Self, Failure> {
        let mut part = path.clone().into_os_string();
        part.push(".part");
        let part = PathBuf::from(part);
        let file = File::create(&part).map_err(refused(&part))?;
        Ok(PartFile { path, part, file, hash: Sha256::new(), length: 0, failed: None, kept: false })
    }

    fn sha256(&mut self) -> [u8; 32] {
        self.hash.finalize_reset().into()
    }

    /// On the disk before it has its name: the marker of a whole folder must not outlive its files in a power cut.
    fn keep(mut self) -> std::result::Result<(), Failure> {
        self.file.sync_all().and_then(|()| fs::rename(&self.part, &self.path)).map_err(refused(&self.path))?;
        self.kept = true;
        Ok(())
    }
}

impl Write for PartFile {
    fn write(&mut self, buf: &[u8]) -> io::Result<usize> {
        let n = match self.file.write(buf) {
            Ok(n) => n,
            Err(e) if e.kind() == ErrorKind::Interrupted => return Err(e),
            Err(e) => {
                self.failed = Some(io::Error::new(e.kind(), e.to_string()));
                return Err(e);
            }
        };
        self.hash.update(&buf[..n]);
        self.length += n as u64;
        Ok(n)
    }

    fn flush(&mut self) -> io::Result<()> {
        self.file.flush()
    }
}

impl Drop for PartFile {
    fn drop(&mut self) {
        if !self.kept {
            let _ = fs::remove_file(&self.part);
        }
    }
}

#[cfg(test)]
#[path = "unpack_tests.rs"]
pub(crate) mod tests;
