// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
//! From the game files to the shader cache: find the shaders, translate them chunk by chunk, keep every finished one. A block with a
//! row in `results.tsv` is never translated again.

use super::guard::{Guard, Need};
use super::run::{Ended, Run};
use super::shaders::{self, Marker, SPIRV, TRANSLATOR_REV};
use super::{archive, tools};
use crate::jobs::Job;
use crate::platform::{self, Priority};
use crate::{fsutil, i18n, Error, Result};
use std::collections::HashSet;
use std::io::Write;
use std::ops::Range;
use std::path::{Path, PathBuf};
use std::sync::atomic::AtomicBool;

const CHUNK: usize = 7000;
const EXTRACT_JOBS: usize = 4;
const MB: u64 = 1 << 20;
const EXTRACTOR: Need = Need { kept: 512 * MB, per_job: 512 * MB };
/// The translator with its fast memory handling (the .NET server mode): 0.45 GB with one job, 0.65 with 8, 0.85 with 14. The sparing one
/// takes 0.3 GB with one job, but more than the fast one from two on, and is no faster with several.
const TRANSLATOR: Need = Need { kept: 512 * MB, per_job: 48 * MB };

fn failed(e: impl std::fmt::Display) -> Error {
    Error::new("build.shaders_failed").detail(e)
}

/// The header and the whole rows of a table; a last row that a stop cut short has no line end and does not count.
pub(super) fn read_tsv(file: &Path) -> std::io::Result<(String, Vec<String>)> {
    let text = std::fs::read_to_string(file)?;
    let whole = &text[..text.rfind('\n').map_or(0, |at| at + 1)];
    let mut lines = whole.lines();
    let header = lines.next().unwrap_or("").to_string();
    Ok((header, lines.filter(|l| !l.is_empty()).map(String::from).collect()))
}

pub(super) fn column(row: &str, n: usize) -> &str {
    row.split('\t').nth(n).unwrap_or("")
}

/// What the shader step is made from.
pub(super) struct Source<'a> {
    pub romfs: &'a Path,
    pub romfs_base: Option<&'a Path>,
    pub main: &'a Path,
    /// The main program's build id: a moved folder of the same game is the same cache.
    pub build: String,
}

impl Source<'_> {
    /// As the earlier builds recorded it.
    fn key(&self) -> String {
        let text = |p: &Path| p.to_string_lossy().replace('\\', "/");
        match self.romfs_base {
            Some(base) => format!("{} over {}", text(self.romfs), text(base)),
            None => text(self.romfs),
        }
    }

    fn made(&self, marker: &Marker) -> bool {
        if marker.build.is_empty() {
            marker.romfs == self.key()
        } else {
            marker.build == self.build
        }
    }
}

/// Brings the cache of `game_dir` to the whole game. `share`: what this takes of the whole job.
pub(super) fn cache(job: &Job, game_dir: &Path, source: &Source, jobs: usize, priority: Priority, share: Range<f32>) -> Result<()> {
    let old = shaders::marker(game_dir);
    if shaders::complete(game_dir) && source.made(&old) {
        return Ok(());
    }
    let cache = game_dir.join("shader_cache");
    let (corpus, spirv) = (game_dir.join(shaders::CORPUS), game_dir.join(SPIRV));
    std::fs::create_dir_all(&spirv).map_err(failed)?;
    archive::clean(game_dir);
    let _ = std::fs::remove_dir_all(cache.join("stage")); // of a Set up that was killed
    let results = spirv.join("results.tsv");
    let done: HashSet<String> = read_tsv(&results).map(|(_, r)| r.iter().map(|r| column(r, 0).into()).collect()).unwrap_or_default();
    // how a cache is stored is decided once, while nothing is translated yet; new ones are packed
    let compact = archive::exists(game_dir) || old.storage == "compact" || (old.storage.is_empty() && done.is_empty());
    let mut marker = Marker {
        romfs: source.key(),
        extracted: old.extracted && source.made(&old),
        complete: false,
        // translations an older translator made stay, and stay marked as its
        translator: if done.is_empty() { TRANSLATOR_REV } else { old.translator },
        storage: if compact { "compact" } else { "loose" }.into(),
        build: source.build.clone(),
        ..old
    };
    shaders::write_marker(game_dir, &marker)?;
    let width = share.end - share.start;
    let mut guard = Guard::new(job, game_dir, jobs);
    let all = corpus.join("unique_all.tsv");
    if !(marker.extracted && all.is_file()) {
        job.phase(i18n::t("build.step_find"), share.start..share.start + width * 0.1);
        extract(job, source, &corpus, &mut guard, priority)?;
        std::fs::rename(corpus.join("unique.tsv"), &all).map_err(failed)?;
        marker.extracted = true;
        shaders::write_marker(game_dir, &marker)?;
    }
    let (header, rows) = read_tsv(&all).map_err(failed)?;
    marker.blocks = rows.len();
    shaders::write_marker(game_dir, &marker)?;
    let todo: Vec<&String> = rows.iter().filter(|row| !done.contains(column(row, 0))).collect();
    let total = rows.len() as u64;
    let mut finished = total - todo.len() as u64;
    job.phase(i18n::t("build.step_translate"), share.start + width * 0.1..share.end);
    for part in todo.chunks(CHUNK) {
        let blocks = Blocks { list: corpus.join("unique.tsv"), header: &header, rows: part.iter().map(|r| r.as_str()).collect(), hash: 0 };
        chunk(job, game_dir, &mut guard, blocks, priority, compact, |n| job.progress(finished + n, total, ""))?;
        finished += part.len() as u64;
        job.progress(finished, total, "");
    }
    // the sources are only needed to translate, several GB
    let _ = std::fs::remove_dir_all(&corpus);
    marker.extracted = false;
    marker.complete = true;
    shaders::write_marker(game_dir, &marker)
}

/// Its lists come at the end only, so one that was stopped starts again from the beginning.
fn extract(job: &Job, source: &Source, corpus: &Path, guard: &mut Guard, priority: Priority) -> Result<()> {
    loop {
        let start = guard.start(EXTRACTOR)?;
        let ended = extract_once(job, source, corpus, guard, start.jobs.min(EXTRACT_JOBS), priority)?;
        if ended.success {
            guard.got_on();
            return Ok(());
        }
        // a worker of its pool that the system ended
        if !ended.short && !(ended.last.contains("BrokenProcessPool") && guard.may_be_memory()) {
            return Err(failed(ended.last));
        }
        guard.stopped()?;
    }
}

fn extract_once(job: &Job, source: &Source, corpus: &Path, guard: &mut Guard, jobs: usize, priority: Priority) -> Result<Ended> {
    let _ = std::fs::remove_file(corpus.join("unique.tsv"));
    let mut command = tools::script(&tools::extractor());
    command.arg("--romfs").arg(source.romfs).arg("--main").arg(source.main).arg("--out").arg(corpus);
    if let Some(base) = source.romfs_base {
        command.arg("--romfs-base").arg(base);
    }
    command.args(["--jobs", &jobs.to_string(), "--progress"]);
    let run = Run { job, priority, stop_file: None, limit: None };
    run.guarded(Some(guard), command, |line| {
        let Some(rest) = line.strip_prefix("scan: ") else { return !line.starts_with("running: ") };
        let mut numbers = rest.split_whitespace().filter_map(|n| n.parse::<u64>().ok());
        if let (Some(done), Some(total)) = (numbers.next(), numbers.next()) {
            job.progress(done, total, "");
        }
        false
    })
}

/// Blocks to translate, as rows of the table `list`, which the translator reads. `hash`: the column with a block's name.
pub(super) struct Blocks<'a> {
    pub list: PathBuf,
    pub header: &'a str,
    pub rows: Vec<&'a str>,
    pub hash: usize,
}

/// Translates them and takes what is finished into the cache, also after a Pause or when memory got short: the rest then follows with
/// fewer jobs. A translator that fails for another reason is run once more with workstation memory handling and two jobs (it has died
/// of the fast settings on a small PC). Returns the rows taken in.
pub(super) fn chunk(
    job: &Job,
    game_dir: &Path,
    guard: &mut Guard,
    blocks: Blocks,
    priority: Priority,
    compact: bool,
    progress: impl Fn(u64),
) -> Result<usize> {
    let stage = game_dir.join("shader_cache").join("stage");
    let input = blocks.list.parent().unwrap_or(game_dir);
    let mut rows = blocks.rows;
    let (mut taken, mut careful) = (0, false);
    loop {
        fsutil::write_atomic(&blocks.list, table(blocks.header, &rows).as_bytes()).map_err(failed)?;
        let start = guard.start(TRANSLATOR)?;
        let jobs = if careful { start.jobs.min(2) } else { start.jobs };
        let fast = !careful && start.spare >= TRANSLATOR.kept + TRANSLATOR.per_job * jobs as u64;
        let _ = std::fs::remove_dir_all(&stage);
        let mut command = std::process::Command::new(tools::translator());
        command.arg("--batch").arg(input).arg("--out").arg(&stage);
        command.args(["--jobs", &jobs.to_string(), "--host", platform::HARNESS_HOST, "--no-val"]);
        command.env("DOTNET_gcServer", if fast { "1" } else { "0" });
        job.log(&format!("translator: {jobs} jobs, {} memory handling", if fast { "fast" } else { "sparing" }));
        let run = Run { job, priority, stop_file: None, limit: None };
        // "  <n>/<count>  <s> s" every 500 blocks
        let ended = run.guarded(Some(guard), command, |line| match line.trim().split_once('/').and_then(|(n, _)| n.parse::<u64>().ok()) {
            Some(n) => {
                progress(taken as u64 + n);
                false
            }
            None => true,
        });
        let has_rows = stage.join("results.tsv").is_file();
        let ended = match ended {
            Ok(ended) => ended,
            Err(e) => {
                if e.is_stopped() && has_rows {
                    commit(game_dir, &stage, compact, guard.may_be_memory())?;
                }
                return Err(e);
            }
        };
        if !ended.success && !ended.short {
            if careful {
                return Err(failed(ended.last));
            }
            careful = true;
            continue;
        }
        let Committed { done, short } = if has_rows { commit(game_dir, &stage, compact, guard.may_be_memory())? } else { Committed::default() };
        taken += done.len();
        if !done.is_empty() {
            guard.got_on();
        }
        if ended.success && short == 0 {
            return Ok(taken);
        }
        rows.retain(|row| !done.contains(column(row, blocks.hash)));
        job.log(&format!("translator: {} blocks finished, {} left, {short} had no memory", done.len(), rows.len()));
        guard.stopped()?;
        if rows.is_empty() {
            return Ok(taken);
        }
    }
}

fn table(header: &str, rows: &[impl AsRef<str>]) -> String {
    let mut text = format!("{header}\n");
    for row in rows {
        text.push_str(row.as_ref());
        text.push('\n');
    }
    text
}

#[derive(Default)]
struct Committed {
    done: HashSet<String>,
    /// Blocks that failed because there was no memory for them: not taken, they are still to be done.
    short: usize,
}

/// The SPIR-V goes into the cache first and the rows last: a row is what makes a block count as done. `may_be_memory`: a block without
/// memory may do better later; else its row is taken as it is.
fn commit(game_dir: &Path, stage: &Path, compact: bool, may_be_memory: bool) -> Result<Committed> {
    let (header, mut rows) = read_tsv(&stage.join("results.tsv")).map_err(failed)?;
    if header.is_empty() {
        return Ok(Committed::default()); // it was ended before its first line
    }
    let all = rows.len();
    // columns (tools/shaders/harness/ResultsTable.cs): 0 = hash, 9 = error, which starts with the name of what was thrown
    rows.retain(|row| !(may_be_memory && column(row, 9).starts_with("OutOfMemoryException")));
    let done: HashSet<String> = rows.iter().map(|r| column(r, 0).into()).collect();
    let spirv = game_dir.join(SPIRV);
    std::fs::create_dir_all(&spirv).map_err(failed)?;
    if compact {
        let hashes: Vec<String> = done.iter().cloned().collect();
        archive::compact(game_dir, Some(stage), Some(&hashes), &AtomicBool::new(false), |_, _| ()).map_err(failed)?;
    } else {
        // only what has its row: the translator may have been stopped in the middle of a file
        for name in done.iter().map(|hash| format!("{hash}.spv")).filter(|name| stage.join(name).is_file()) {
            std::fs::rename(stage.join(&name), spirv.join(&name)).map_err(failed)?;
        }
    }
    append_rows(&spirv.join("results.tsv"), &header, &rows).map_err(failed)?;
    let _ = std::fs::remove_dir_all(stage);
    Ok(Committed { done, short: all - rows.len() })
}

fn append_rows(results: &Path, header: &str, rows: &[String]) -> std::io::Result<()> {
    let new = results.metadata().map_or(true, |m| m.len() == 0);
    let text = table(header, rows);
    let text = if new { &text[..] } else { &text[header.len() + 1..] };
    let mut file = std::fs::OpenOptions::new().create(true).append(true).open(results)?;
    file.write_all(text.as_bytes())?;
    file.sync_all()
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn finished_blocks_are_packed_and_listed_once() {
        let dir = fsutil::TestDir::new("commit");
        let stage = dir.join("shader_cache/stage");
        let hash = "0123456789abcdef";
        fsutil::write_atomic(&stage.join("results.tsv"), format!("hash\tstatus\n{hash}\tok\ncut").as_bytes()).unwrap();
        fsutil::write_atomic(&stage.join(format!("{hash}.spv")), &[1; 64]).unwrap();
        assert_eq!(commit(&dir, &stage, true, true).unwrap().done.len(), 1);
        assert_eq!(archive::Archive::open(&dir).read(hash).unwrap(), [1; 64]);
        assert_eq!(read_tsv(&dir.join(SPIRV).join("results.tsv")).unwrap().1, [format!("{hash}\tok")]);
        assert!(!stage.exists());
        fsutil::write_atomic(&stage.join("results.tsv"), b"").unwrap();
        assert!(commit(&dir, &stage, true, true).unwrap().done.is_empty());
        assert!(read_tsv(&dir.join(SPIRV).join("results.tsv")).unwrap().0.starts_with("hash"));
    }

    #[test]
    fn a_moved_folder_of_the_same_game_keeps_its_cache() {
        let source = Source { romfs: Path::new("b"), romfs_base: None, main: Path::new("m"), build: "x".into() };
        assert!(source.made(&Marker { romfs: "a".into(), build: "x".into(), ..Marker::default() }));
        assert!(source.made(&Marker { romfs: "b".into(), ..Marker::default() }));
        assert!(!source.made(&Marker { romfs: "a".into(), ..Marker::default() }));
    }
}
