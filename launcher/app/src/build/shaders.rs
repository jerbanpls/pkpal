// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
//! The shader cache after Set up. Its folders, marker and archive format stay as they are: a valid cache is never thrown away.

use super::guard::Guard;
use super::{archive, checks, translate};
use crate::jobs::Job;
use crate::platform::{self, Priority};
use crate::{fsutil, Error, Explain, Result};
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};

/// The loose translations and `results.tsv`, in the game folder.
pub(super) const SPIRV: &str = "shader_cache/spirv";
/// The shader sources, there until all are translated.
pub(super) const CORPUS: &str = "shader_cache/corpus";
/// Where the game leaves the shaders it met and the cache lacked.
pub(super) const MISSING: &str = "shader_cache/missing";
/// The same, gathered by the launcher.
pub(super) const RUNTIME: &str = "shader_cache/runtime";
/// The translator's revision, as the earlier builds wrote it into the marker.
pub(super) const TRANSLATOR_REV: u32 = 2;

/// `shader_cache/setup.json`. The fields of the earlier builds, and `build`: the game program the cache was made from.
#[derive(Serialize, Deserialize, Clone, Debug, Default, PartialEq)]
#[serde(default)]
pub(super) struct Marker {
    pub romfs: String,
    pub extracted: bool,
    pub blocks: usize,
    pub complete: bool,
    /// Not complete, but the game can be played: the shaders every session needs are there (`first_shaders.txt`).
    #[serde(skip_serializing_if = "std::ops::Not::not")]
    pub playable: bool,
    pub translator: u32,
    pub storage: String,
    #[serde(skip_serializing_if = "String::is_empty")]
    pub build: String,
    #[serde(flatten)]
    pub others: serde_json::Map<String, serde_json::Value>,
}

pub(super) fn marker(game_dir: &Path) -> Marker {
    let text = std::fs::read(game_dir.join("shader_cache").join("setup.json"));
    text.ok().and_then(|t| serde_json::from_slice(&t).ok()).unwrap_or_default()
}

pub(super) fn write_marker(game_dir: &Path, marker: &Marker) -> Result<()> {
    let file = game_dir.join("shader_cache").join("setup.json");
    let text = serde_json::to_string_pretty(marker).or_error("error.internal")?;
    fsutil::write_atomic(&file, text.as_bytes()).map_err(|e| Error::new("files.cannot_write").with("folder", file.display()).detail(e))
}

/// A finished cache is in place.
pub(super) fn complete(game_dir: &Path) -> bool {
    marker(game_dir).complete && game_dir.join(SPIRV).join("results.tsv").is_file()
}

/// Not all shaders are translated, but those every session needs.
pub fn playable(game_dir: &Path) -> bool {
    marker(game_dir).playable && game_dir.join(SPIRV).join("results.tsv").is_file()
}

/// The blocks this translator has refused already; one that only lacked memory is not among them.
fn refused(game_dir: &Path) -> std::collections::HashSet<String> {
    if marker(game_dir).translator != TRANSLATOR_REV {
        return Default::default();
    }
    let (_, rows) = translate::read_tsv(&game_dir.join(SPIRV).join("results.tsv")).unwrap_or_default();
    // columns as in translate.rs commit(): 0 = hash, 9 = error
    let failed = |row: &&String| !translate::column(row, 9).is_empty() && !translate::column(row, 9).starts_with("OutOfMemoryException");
    rows.iter().filter(failed).map(|row| translate::column(row, 0).to_string()).collect()
}

/// Translates the shaders the last session met and the cache lacked, and returns how many it has now. Ok(0): none.
pub fn add_missing(job: &Job, game_dir: &Path) -> Result<usize> {
    let runtime = game_dir.join(RUNTIME);
    let list = runtime.join("manifest.tsv");
    let io = |e: std::io::Error| Error::new("build.shaders_failed").detail(e);
    gather(&game_dir.join(MISSING), &runtime).map_err(io)?;
    let Ok((header, rows)) = translate::read_tsv(&list) else { return Ok(0) };
    let (cache, refused) = (archive::Archive::open(game_dir), refused(game_dir));
    // manifest columns (runtime nvn_shaders.cpp dump_missing_block): 10 = hash, 11 = code file, 12 = control file
    let lacks = |cache: &archive::Archive, row: &str| !archive::has_translation(&game_dir.join(SPIRV), cache, translate::column(row, 10));
    let todo: Vec<&String> = rows.iter().filter(|row| !refused.contains(translate::column(row, 10)) && lacks(&cache, row)).collect();
    if todo.is_empty() {
        return Ok(0);
    }
    let input = game_dir.join("shader_cache").join("runtime_todo");
    let mut found = Vec::new();
    for row in &todo {
        let mut fields: Vec<String> = row.split('\t').map(String::from).collect();
        for field in fields.iter_mut().skip(11).take(2) {
            *field = runtime.join(&*field).to_string_lossy().replace('\\', "/");
        }
        found.push(fields.join("\t"));
    }
    let blocks = translate::Blocks { list: input.join("manifest.tsv"), header: &header, rows: found.iter().map(String::as_str).collect(), hash: 10 };
    let compact = archive::exists(game_dir);
    let jobs = checks::jobs_for(cpus(), None, false).0;
    let mut guard = Guard::new(job, game_dir, jobs);
    let done = translate::chunk(job, game_dir, &mut guard, blocks, Priority::Low, compact, |_| ());
    let _ = std::fs::remove_dir_all(&input);
    done?;
    let cache = archive::Archive::open(game_dir);
    let without = todo.iter().filter(|row| lacks(&cache, row)).count();
    if without > 0 {
        job.log(&format!("shaders: {without} of {} could not be translated", todo.len()));
    }
    Ok(todo.len() - without)
}

pub(super) fn cpus() -> usize {
    std::thread::available_parallelism().map_or(2, |n| n.get())
}

/// Moves what the game dumped into `runtime`, each block once.
fn gather(missing: &Path, runtime: &Path) -> std::io::Result<()> {
    let Ok((header, rows)) = translate::read_tsv(&missing.join("manifest.tsv")) else { return Ok(()) };
    std::fs::create_dir_all(runtime)?;
    let list = runtime.join("manifest.tsv");
    let (old_header, mut kept) = translate::read_tsv(&list).unwrap_or_default();
    let mut known: std::collections::HashSet<String> = kept.iter().map(|r| translate::column(r, 10).into()).collect();
    for row in rows {
        if !known.insert(translate::column(&row, 10).into()) {
            continue;
        }
        // both are moved also when the first is lost; the game dumps a block that is dropped here again
        let code = moved(missing, runtime, translate::column(&row, 11))?;
        if moved(missing, runtime, translate::column(&row, 12))? && code {
            kept.push(row);
        }
    }
    let header = if old_header.is_empty() { header } else { old_header };
    fsutil::write_atomic(&list, (header + "\n" + &kept.join("\n") + "\n").as_bytes())?;
    std::fs::remove_dir_all(missing)
}

/// False: the file is in neither folder. One already in `to` was moved by a gathering that was cut off before it wrote its list.
fn moved(from: &Path, to: &Path, file: &str) -> std::io::Result<bool> {
    match std::fs::rename(from.join(file), to.join(file)) {
        Err(e) if e.kind() == std::io::ErrorKind::NotFound => Ok(to.join(file).is_file()),
        done => done.map(|()| true),
    }
}

/// What could be freed: a cache of loose files (packing it saves about 19 GB) and leftovers of an earlier Set up.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct Spare {
    pub loose_bytes: u64,
    pub leftover_bytes: u64,
}

/// Leftovers count only beside a finished cache: before that, a later Set up goes on from them.
fn leftovers(game_dir: &Path) -> Vec<PathBuf> {
    if !complete(game_dir) {
        return Vec::new();
    }
    let names = ["corpus", "stage", "stage_missing", "stage_linkdata", "linkdata", "runtime_todo", "warmup"];
    names.iter().map(|n| game_dir.join("shader_cache").join(n)).filter(|p| p.is_dir()).collect()
}

fn size_of(folder: &Path) -> u64 {
    let entries = std::fs::read_dir(folder).into_iter().flatten().flatten();
    entries
        .map(|e| match e.file_type() {
            Ok(kind) if kind.is_dir() => size_of(&e.path()),
            _ => e.metadata().map_or(0, |m| m.len()),
        })
        .sum()
}

pub fn spare(game_dir: &Path) -> Result<Spare> {
    Ok(Spare {
        loose_bytes: archive::loose_files(game_dir).iter().map(|(_, bytes)| bytes).sum(),
        leftover_bytes: leftovers(game_dir).iter().map(|p| size_of(p)).sum(),
    })
}

/// Packs the loose files and clears the leftovers; only when the player asks.
pub fn tidy(job: &Job, game_dir: &Path) -> Result<String> {
    if platform::game_running() {
        return Err(Error::new("build.game_running"));
    }
    job.phase(crate::i18n::t("build.step_tidy"), 0.0..1.0);
    let packed = archive::compact(game_dir, job.stop_flag(), |done, total| job.progress(done, total, ""));
    let (_, finished) = packed.map_err(|e| Error::new("build.shaders_failed").detail(e))?;
    if !finished {
        return Err(Error::stopped());
    }
    for folder in leftovers(game_dir) {
        std::fs::remove_dir_all(&folder).map_err(|e| Error::new("files.cannot_write").with("folder", folder.display()).detail(e))?;
    }
    if complete(game_dir) {
        write_marker(game_dir, &Marker { storage: "compact".into(), ..marker(game_dir) })?;
    }
    Ok(crate::i18n::t("build.tidied").into())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn the_marker_of_an_earlier_build_is_read_and_its_fields_kept() {
        let dir = fsutil::TestDir::new("marker");
        let old = r#"{"romfs":"r","extracted":false,"blocks":3,"complete":true,"translator":2,"storage":"compact","later":1}"#;
        fsutil::write_atomic(&dir.join("shader_cache/setup.json"), old.as_bytes()).unwrap();
        let read = marker(&dir);
        assert!(read.complete && read.blocks == 3 && !complete(&dir)); // no results.tsv yet
        write_marker(&dir, &read).unwrap();
        assert_eq!(marker(&dir), read);
        assert_eq!(read.others["later"], 1);
    }

    #[test]
    fn dumped_blocks_are_gathered_once_and_leftovers_wait_for_a_finished_cache() {
        let dir = fsutil::TestDir::new("gather");
        let row = "0\t1\t2\t3\t4\t5\t6\t7\t8\t9\thash\tc.bin\tk.bin";
        for (name, text) in [("manifest.tsv", format!("h\n{row}\n{row}\n")), ("c.bin", "c".into()), ("k.bin", "k".into())] {
            fsutil::write_atomic(&dir.join(MISSING).join(name), text.as_bytes()).unwrap();
        }
        gather(&dir.join(MISSING), &dir.join(RUNTIME)).unwrap();
        assert_eq!(translate::read_tsv(&dir.join(RUNTIME).join("manifest.tsv")).unwrap().1, [row]);
        assert!(!dir.join(MISSING).exists() && dir.join(RUNTIME).join("c.bin").is_file());
        std::fs::create_dir_all(dir.join("shader_cache/corpus")).unwrap();
        assert!(leftovers(&dir).is_empty());
    }

    #[test]
    fn a_shader_the_translator_refused_is_not_tried_again() {
        let dir = fsutil::TestDir::new("refused");
        let row = |hash: &str, error: &str| format!("{hash}\t1\t2\t3\t4\t5\t6\t7\t8\t{error}\n");
        let results = format!("h\n{}{}{}", row("bad", "Exception: x"), row("full", "OutOfMemoryException: x"), row("good", ""));
        fsutil::write_atomic(&dir.join(SPIRV).join("results.tsv"), results.as_bytes()).unwrap();
        write_marker(&dir, &Marker { translator: TRANSLATOR_REV, ..Marker::default() }).unwrap();
        assert_eq!(refused(&dir).into_iter().collect::<Vec<_>>(), ["bad"]);
        write_marker(&dir, &Marker { translator: TRANSLATOR_REV - 1, ..Marker::default() }).unwrap();
        assert!(refused(&dir).is_empty(), "a newer translator tries again");
    }

    #[test]
    fn gathering_goes_on_after_it_was_cut_off() {
        let dir = fsutil::TestDir::new("gather-again");
        let (missing, runtime) = (dir.join(MISSING), dir.join(RUNTIME));
        let row = |n: u8| format!("0\t1\t2\t3\t4\t5\t6\t7\t8\t9\thash{n}\tc{n}\tk{n}");
        fsutil::write_atomic(&missing.join("manifest.tsv"), format!("h\n{}\n{}\n{}\n", row(1), row(2), row(3)).as_bytes()).unwrap();
        // 1 was moved and not listed yet, 2 is still there, 3 is lost
        for file in [runtime.join("c1"), runtime.join("k1"), missing.join("c2"), missing.join("k2"), missing.join("c3")] {
            fsutil::write_atomic(&file, b"x").unwrap();
        }
        gather(&missing, &runtime).unwrap();
        assert_eq!(translate::read_tsv(&runtime.join("manifest.tsv")).unwrap().1, [row(1), row(2)]);
        assert!(!missing.exists());
    }
}
