// SPDX-License-Identifier: GPL-3.0-or-later
// From Recompia's launcher (savebackup.rs, GPL-3.0-or-later), reshaped by PKPal.
//! Copies of the active player's save in `save-backups/` (docs/save-backups.md). A copy made while the game runs is kept only when
//! no commit of the runtime was under way and nothing changed meanwhile.

use super::{account, list as players, settings, swap};
use crate::{fsutil, log, paths, timefmt, Error, Explain, Result};
use serde::{Deserialize, Serialize};
use sha2::{Digest, Sha256};
use std::fs;
use std::io;
use std::path::{Path, PathBuf};
use std::time::Duration;

const DIR: &str = "save-backups";
const MANIFEST: &str = "manifest.json";
const DATA: &str = "data";
const META: &str = "meta";
const DEFAULT_KEEP: u32 = 10;
const MAX_KEEP: u32 = 50;
const MAX_MINUTES: u32 = 240;
/// Copies made before the launcher replaces a save are kept apart from the others, this many of them.
const KEEP_BEFORE: usize = 3;
const AUTO: &str = "auto";
const EXIT: &str = "exit";
const MANUAL: &str = "manual";
const BEFORE: &str = "before-restore";
/// The earlier builds' copy before a save edit.
const BEFORE_EDIT: &str = "before-edit";

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Kind {
    Timed,
    AfterPlay,
    ByHand,
    /// Made by `restore` and by an import, of the save they replace.
    Before,
}

impl Kind {
    fn word(self) -> &'static str {
        match self {
            Kind::Timed => AUTO,
            Kind::AfterPlay => EXIT,
            Kind::ByHand => MANUAL,
            Kind::Before => BEFORE,
        }
    }

    fn of(word: &str) -> Kind {
        match word {
            AUTO => Kind::Timed,
            EXIT => Kind::AfterPlay,
            BEFORE | BEFORE_EDIT => Kind::Before,
            _ => Kind::ByHand,
        }
    }
}

#[derive(Clone, Debug, PartialEq)]
pub struct Copy {
    /// The folder's name; what `restore` takes.
    pub name: String,
    pub kind: Kind,
    /// Seconds since 1970, for `timefmt`.
    pub at: u64,
    /// The profile's name when the copy was made.
    pub player: String,
    pub bytes: u64,
}

/// manifest.json.
#[derive(Serialize, Deserialize, Clone)]
struct Manifest {
    version: u32,
    name: String,
    /// `yyyy-mm-ddThh:mm:ssZ`
    created: String,
    kind: String,
    key: String,
    profile: String,
    files: u64,
    bytes: u64,
    /// SHA-256 over the file paths and contents
    hash: String,
}

impl Manifest {
    fn copy(&self) -> Copy {
        let at = timefmt::parse_iso(&self.created).unwrap_or(0);
        Copy { name: self.name.clone(), kind: Kind::of(&self.kind), at, player: self.profile.clone(), bytes: self.bytes }
    }
}

fn root(game_dir: &Path, key: &str) -> PathBuf {
    game_dir.join(DIR).join(key)
}

/// Newest first; a folder without a manifest that reads is not a copy.
fn manifests(game_dir: &Path, key: &str) -> Result<Vec<Manifest>> {
    let folder = root(game_dir, key);
    let entries = match fs::read_dir(&folder) {
        Ok(e) => e,
        Err(e) if e.kind() == io::ErrorKind::NotFound => return Ok(Vec::new()),
        Err(e) => return Err(Error::new("players.backup_failed").detail(e)),
    };
    let mut found: Vec<Manifest> = entries
        .flatten()
        .filter_map(|e| {
            let text = fs::read_to_string(e.path().join(MANIFEST)).ok()?;
            let mut m: Manifest = serde_json::from_str(&text).ok()?;
            m.name = e.file_name().to_string_lossy().into_owned(); // the folder is the name
            (!m.name.starts_with('.')).then_some(m)
        })
        .collect();
    found.sort_by(|a, b| b.name.cmp(&a.name));
    Ok(found)
}

/// Newest first.
pub fn list(game_dir: &Path) -> Result<Vec<Copy>> {
    Ok(manifests(game_dir, &account::locate(game_dir).1)?.iter().map(Manifest::copy).collect())
}

pub(super) type Listing = Vec<(String, u64, u128)>;

/// Path, size and time of every file below `folder`: the same before and after a copy when nobody wrote meanwhile.
pub(super) fn listing(folder: &Path) -> io::Result<Listing> {
    fn walk(dir: &Path, base: &Path, out: &mut Listing) -> io::Result<()> {
        let mut entries: Vec<_> = fs::read_dir(dir)?.collect::<std::result::Result<_, _>>()?;
        entries.sort_by_key(|e| e.file_name());
        for e in entries {
            let path = e.path();
            let data = fs::metadata(&path)?;
            if data.is_dir() {
                walk(&path, base, out)?;
            } else {
                let at = data.modified().ok().and_then(|m| m.duration_since(std::time::UNIX_EPOCH).ok()).map_or(0, |d| d.as_nanos());
                out.push((path.strip_prefix(base).unwrap_or(&path).to_string_lossy().replace('\\', "/"), data.len(), at));
            }
        }
        Ok(())
    }
    let mut out = Vec::new();
    walk(folder, folder, &mut out)?;
    Ok(out)
}

/// (hash, files, bytes) of a copy: every file as path, length and bytes, then the .meta.
fn digest(data: &Path, meta: &Path) -> io::Result<(String, u64, u64)> {
    let mut hash = Sha256::new();
    let (mut files, mut bytes) = (0u64, 0u64);
    for (name, len, _) in listing(data)? {
        hash.update(name.as_bytes());
        hash.update([0u8]);
        hash.update(len.to_le_bytes());
        hash.update(fs::read(data.join(&name))?);
        files += 1;
        bytes += len;
    }
    if meta.is_file() {
        let text = fs::read(meta)?;
        hash.update(b"meta\0");
        hash.update(&text);
        bytes += text.len() as u64;
    }
    Ok((hash.finalize().iter().map(|b| format!("{b:02x}")).collect(), files, bytes))
}

fn commit_pending(save: &Path, key: &str) -> bool {
    let (commit, journal) = (format!("{key}.commit"), format!("{key}.journal."));
    fs::read_dir(save.join("account"))
        .is_ok_and(|rd| rd.flatten().any(|e| e.file_name().to_str().is_some_and(|n| n == commit || n.starts_with(&journal))))
}

/// The save the game had decided on but had not finished moving in when it ended: the folder is part old, part new until the next
/// start of the game finishes it. A journal alone is undecided and changes nothing.
pub(super) fn half_saved(save: &Path, key: &str) -> bool {
    save.join("account").join(format!("{key}.commit")).exists()
}

fn free_name(folder: &Path, kind: &str) -> String {
    let base = format!("{}-{kind}", fsutil::file_stamp());
    (1..1000)
        .map(|i| if i == 1 { base.clone() } else { format!("{base}-{i}") })
        .find(|n| !folder.join(n).exists() && !folder.join(format!(".tmp-{n}")).exists())
        .unwrap_or(base)
}

/// `20261212-052301` to `2026-12-12T05:23:01Z`.
fn now_iso() -> String {
    let s = fsutil::file_stamp();
    format!("{}-{}-{}T{}:{}:{}Z", &s[..4], &s[4..6], &s[6..8], &s[9..11], &s[11..13], &s[13..15])
}

/// Removes what is beyond the limits, and half-made copies older than a quarter of an hour. Copies made by hand and kinds this launcher
/// does not know stay: `keep` counts the automatic ones only.
/// Of the copies before a change those go first whose save another copy holds too: trying one copy after the other must not push out
/// the player's newest progress.
fn prune(game_dir: &Path, key: &str, keep: u32) {
    let folder = root(game_dir, key);
    let all = manifests(game_dir, key).unwrap_or_default();
    let of = |kinds: &'static [&'static str]| all.iter().filter(move |m| kinds.contains(&m.kind.as_str()));
    let (kept, mut gone): (Vec<_>, Vec<_>) = of(&[AUTO, EXIT]).enumerate().partition(|(i, _)| *i < keep as usize);
    let mut before: Vec<_> = of(&[BEFORE, BEFORE_EDIT]).collect();
    while before.len() > KEEP_BEFORE {
        let held = |m: &Manifest| before.iter().filter(|b| b.hash == m.hash).count() > 1 || kept.iter().map(|(_, k)| *k).chain(of(&[MANUAL])).any(|k| k.hash == m.hash);
        let least = before.iter().rposition(|m| held(m)).unwrap_or(before.len() - 1);
        gone.push((0, before.remove(least)));
    }
    for (_, m) in gone {
        let _ = fs::remove_dir_all(folder.join(&m.name));
    }
    for e in fs::read_dir(&folder).into_iter().flatten().flatten() {
        let age = e.metadata().and_then(|m| m.modified()).ok().and_then(|m| m.elapsed().ok());
        if e.file_name().to_string_lossy().starts_with(".tmp-") && age.is_some_and(|d| d > Duration::from_secs(900)) {
            let _ = fs::remove_dir_all(e.path());
        }
    }
}

/// Whether the active player has a save at all.
pub fn has_save(game_dir: &Path) -> bool {
    let (save, key) = account::locate(game_dir);
    save.join("account").join(key).is_dir()
}

/// None: the save has not changed since the newest copy, or there is none yet. A copy by hand is made too when only an automatic one
/// holds the save: that one goes when its turn comes.
pub fn make(game_dir: &Path, kind: Kind) -> Result<Option<Copy>> {
    let (save, key) = account::locate(game_dir);
    let live = save.join("account").join(&key);
    if !live.is_dir() {
        return Ok(None);
    }
    let meta = save.join("account").join(format!("{key}.meta"));
    let folder = root(game_dir, &key);
    fs::create_dir_all(&folder).or_error("players.backup_failed")?;
    for attempt in 0..3 {
        if attempt > 0 {
            std::thread::sleep(Duration::from_millis(if cfg!(test) { 5 } else { 1000 }));
        }
        let running = super::game_running();
        // before a restore or an import the folder is copied as it is; swap.rs keeps the rest of it aside
        if !running && kind != Kind::Before && half_saved(&save, &key) {
            return Err(Error::new("players.save_unfinished"));
        }
        if running && commit_pending(&save, &key) {
            continue;
        }
        let before = listing(&live).or_error("players.backup_failed")?;
        let name = free_name(&folder, kind.word());
        let temp = folder.join(format!(".tmp-{name}"));
        let copied = swap::stage(&live, &temp.join(DATA)).and_then(|_| {
            if meta.is_file() {
                fs::copy(&meta, temp.join(META))?;
            }
            Ok(())
        });
        if let Err(e) = copied {
            let _ = fs::remove_dir_all(&temp);
            if !running {
                return Err(Error::new("players.backup_failed").detail(e));
            }
            continue;
        }
        let stable = listing(&live).is_ok_and(|after| after == before) && !(running && commit_pending(&save, &key));
        if !stable {
            let _ = fs::remove_dir_all(&temp);
            continue;
        }
        let finished = finish(game_dir, &key, kind, &folder, &temp, name);
        if finished.as_ref().map_or(true, Option::is_none) {
            let _ = fs::remove_dir_all(&temp);
        }
        return finished;
    }
    Err(Error::new("players.backup_busy"))
}

fn finish(game_dir: &Path, key: &str, kind: Kind, folder: &Path, temp: &Path, name: String) -> Result<Option<Copy>> {
    let (hash, files, bytes) = digest(&temp.join(DATA), &temp.join(META)).or_error("players.backup_failed")?;
    let newest = manifests(game_dir, key)?.into_iter().find(|m| kind != Kind::ByHand || m.kind == MANUAL);
    if kind != Kind::Before && newest.is_some_and(|m| m.hash == hash) {
        return Ok(None);
    }
    let manifest = Manifest {
        version: 1,
        name: name.clone(),
        created: now_iso(),
        kind: kind.word().into(),
        key: key.into(),
        profile: players::load(game_dir)?.active().name.clone(),
        files,
        bytes,
        hash,
    };
    let text = serde_json::to_string_pretty(&manifest).or_error("error.internal")?;
    fsutil::write_atomic(&temp.join(MANIFEST), text.as_bytes()).or_error("players.backup_failed")?;
    fs::rename(temp, folder.join(&name)).or_error("players.backup_failed")?;
    prune(game_dir, key, plan(game_dir)?.keep);
    Ok(Some(manifest.copy()))
}

/// Puts a copy back, after copying the present save. A failure leaves the present save as it was.
pub fn restore(game_dir: &Path, name: &str) -> Result<()> {
    super::idle()?;
    let (save, key) = account::locate(game_dir);
    let entry = manifests(game_dir, &key)?.into_iter().find(|m| m.name == name && m.key == key).ok_or_else(|| Error::new("players.backup_gone"))?;
    let source = root(game_dir, &key).join(&entry.name);
    if !source.join(DATA).is_dir() {
        return Err(Error::new("players.backup_incomplete"));
    }
    let accounts = save.join("account");
    fs::create_dir_all(&accounts).or_error("players.restore_failed")?;
    let stamp = fsutil::file_stamp();
    let staged = fsutil::temp_beside(&accounts.join(format!("{key}.restore-{stamp}")));
    // staged and checked before the copy of the present save: making that one may prune the copy being restored
    let ready = (|| -> Result<Option<Vec<u8>>> {
        swap::stage(&source.join(DATA), &staged).or_error("players.restore_failed")?;
        let meta = source.join(META);
        let (hash, _, _) = digest(&staged, &meta).or_error("players.restore_failed")?;
        if hash != entry.hash {
            return Err(Error::new("players.backup_incomplete"));
        }
        let meta = if meta.is_file() { Some(fs::read(meta).or_error("players.restore_failed")?) } else { None };
        make(game_dir, Kind::Before)?;
        Ok(meta)
    })();
    let meta = match ready {
        Ok(meta) => meta,
        Err(e) => {
            let _ = fs::remove_dir_all(&staged);
            return Err(e);
        }
    };
    let aside = fsutil::temp_beside(&accounts.join(format!("{key}.replaced-{stamp}")));
    let leftovers = swap::swap(&save, &key, &staged, meta.as_deref(), &aside).or_error("players.restore_failed")?;
    // the copy holds the old save; an unfinished commit is in no copy, so then what was moved away stays
    if leftovers {
        log::line("save", &format!("kept the files of an unfinished game in {}", aside.display()));
    } else {
        let _ = fs::remove_dir_all(&aside);
    }
    Ok(())
}

/// pkp.ini `[backup]`.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Plan {
    /// Minutes between copies while playing; 0: none.
    pub every: u32,
    pub after_play: bool,
    /// How many automatic ones are kept.
    pub keep: u32,
}

const EVERY: settings::Key = settings::Key(settings::File::Game, "backup", "interval_minutes");
const AFTER: settings::Key = settings::Key(settings::File::Game, "backup", "on_exit");
const KEEP: settings::Key = settings::Key(settings::File::Game, "backup", "keep");

/// Without `on_exit` in the file the copy after play goes with the timed ones, as in the earlier builds: nothing is on unasked.
pub fn plan(game_dir: &Path) -> Result<Plan> {
    let ini = super::read_ini(&game_dir.join(paths::PKP_INI));
    let number = |key: &str| ini.get("backup", key).and_then(|v| v.trim().parse::<u32>().ok());
    let every = number("interval_minutes").filter(|m| *m <= MAX_MINUTES).unwrap_or(0);
    let keep = number("keep").filter(|k| *k >= 1).map_or(DEFAULT_KEEP, |k| k.min(MAX_KEEP));
    let after_play = match ini.get("backup", "on_exit") {
        Some(v) => !matches!(v.trim().to_ascii_lowercase().as_str(), "0" | "false" | "no" | "off"),
        None => every > 0,
    };
    Ok(Plan { every, after_play, keep })
}

pub fn set_plan(game_dir: &Path, plan: Plan) -> Result<()> {
    let every = plan.every.min(MAX_MINUTES).to_string();
    let keep = plan.keep.clamp(1, MAX_KEEP).to_string();
    let after = if plan.after_play { "1" } else { "0" };
    settings::set(game_dir, &[(EVERY, Some(&every)), (AFTER, Some(after)), (KEEP, Some(&keep))])
}

#[cfg(test)]
#[path = "backup_tests.rs"]
mod tests;
