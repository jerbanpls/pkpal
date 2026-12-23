// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
//! The shader cache after Set up. Its folders, marker and archive format stay as they are: a valid cache is never thrown away.

use super::{archive, checks, translate};
use crate::jobs::Job;
use crate::platform::{self, Priority};
use crate::{fsutil, Error, Explain, Result};
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};

/// The loose translations and `results.tsv`, in the game folder.
pub(super) const SPIRV: &str = "shader_cache/spirv";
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

/// Translates the shaders the last session met and the cache lacked. Ok(0): none.
pub fn add_missing(job: &Job, game_dir: &Path) -> Result<usize> {
    let runtime = game_dir.join(RUNTIME);
    let list = runtime.join("manifest.tsv");
    let io = |e: std::io::Error| Error::new("build.shaders_failed").detail(e);
    gather(&game_dir.join(MISSING), &runtime).map_err(io)?;
    let Ok((header, rows)) = translate::read_tsv(&list) else { return Ok(0) };
    let cache = archive::Archive::open(game_dir);
    // manifest columns (runtime nvn_shaders.cpp dump_missing_block): 10 = hash, 11 = code file, 12 = control file
    let todo: Vec<&String> = rows
        .iter()
        .filter(|row| !archive::has_translation(&game_dir.join(SPIRV), &cache, translate::column(row, 10)))
        .collect();
    if todo.is_empty() {
        return Ok(0);
    }
    let input = game_dir.join("shader_cache").join("runtime_todo");
    let mut text = header + "\n";
    for row in todo {
        let mut fields: Vec<String> = row.split('\t').map(String::from).collect();
        for field in fields.iter_mut().skip(11).take(2) {
            *field = runtime.join(&*field).to_string_lossy().replace('\\', "/");
        }
        text = text + &fields.join("\t") + "\n";
    }
    fsutil::write_atomic(&input.join("manifest.tsv"), text.as_bytes()).map_err(io)?;
    let compact = archive::exists(game_dir);
    let jobs = checks::jobs_for(cpus(), platform::this_pc::memory_total(), false).0;
    let done = translate::chunk(job, game_dir, &input, jobs, Priority::Low, compact, |_| ());
    let _ = std::fs::remove_dir_all(&input);
    done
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
        for file in [translate::column(&row, 11), translate::column(&row, 12)] {
            std::fs::rename(missing.join(file), runtime.join(file))?;
        }
        kept.push(row);
    }
    let header = if old_header.is_empty() { header } else { old_header };
    fsutil::write_atomic(&list, (header + "\n" + &kept.join("\n") + "\n").as_bytes())?;
    std::fs::remove_dir_all(missing)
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
    let packed = archive::compact(game_dir, None, None, job.stop_flag(), |done, total| job.progress(done, total, ""));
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
}
