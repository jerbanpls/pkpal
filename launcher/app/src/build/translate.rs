// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
//! From the game files to the shader cache: find the shaders, translate them chunk by chunk, keep every finished one. A block with a
//! row in `results.tsv` is never translated again.

use super::run::Run;
use super::shaders::{self, Marker, SPIRV, TRANSLATOR_REV};
use super::{archive, tools};
use crate::jobs::Job;
use crate::platform::{self, Priority};
use crate::{fsutil, i18n, Error, Result};
use std::collections::HashSet;
use std::io::Write;
use std::ops::Range;
use std::path::Path;
use std::sync::atomic::AtomicBool;

const CHUNK: usize = 7000;
const EXTRACT_JOBS: usize = 4;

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
    let (corpus, spirv) = (cache.join("corpus"), game_dir.join(SPIRV));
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
    let all = corpus.join("unique_all.tsv");
    if !(marker.extracted && all.is_file()) {
        job.phase(i18n::t("build.step_find"), share.start..share.start + width * 0.1);
        extract(job, source, &corpus, jobs, priority)?;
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
        let mut text = header.clone() + "\n";
        for row in part {
            text = text + row + "\n";
        }
        fsutil::write_atomic(&corpus.join("unique.tsv"), text.as_bytes()).map_err(failed)?;
        chunk(job, game_dir, &corpus, jobs, priority, compact, |n| job.progress(finished + n, total, ""))?;
        finished += part.len() as u64;
        job.progress(finished, total, "");
    }
    // the sources are only needed to translate, several GB
    let _ = std::fs::remove_dir_all(&corpus);
    marker.extracted = false;
    marker.complete = true;
    shaders::write_marker(game_dir, &marker)
}

fn extract(job: &Job, source: &Source, corpus: &Path, jobs: usize, priority: Priority) -> Result<()> {
    let _ = std::fs::remove_file(corpus.join("unique.tsv"));
    let mut command = tools::script(&tools::extractor());
    command.arg("--romfs").arg(source.romfs).arg("--main").arg(source.main).arg("--out").arg(corpus);
    if let Some(base) = source.romfs_base {
        command.arg("--romfs-base").arg(base);
    }
    command.args(["--jobs", &jobs.clamp(1, EXTRACT_JOBS).to_string(), "--progress"]);
    let run = Run { job, priority, stop_file: None, limit: None };
    let ended = run.tool(command, |line| {
        let Some(rest) = line.strip_prefix("scan: ") else { return !line.starts_with("running: ") };
        let mut numbers = rest.split_whitespace().filter_map(|n| n.parse::<u64>().ok());
        if let (Some(done), Some(total)) = (numbers.next(), numbers.next()) {
            job.progress(done, total, "");
        }
        false
    })?;
    if ended.success { Ok(()) } else { Err(failed(ended.last)) }
}

/// Translates the blocks `input` lists and takes what is finished into the cache, also after a Pause. A translator that fails is
/// run once more with workstation memory handling and two jobs (it has died of the fast settings on a small PC). Returns the rows
/// taken in.
pub(super) fn chunk(
    job: &Job,
    game_dir: &Path,
    input: &Path,
    jobs: usize,
    priority: Priority,
    compact: bool,
    progress: impl Fn(u64),
) -> Result<usize> {
    let stage = game_dir.join("shader_cache").join("stage");
    let _ = std::fs::remove_dir_all(&stage);
    let mut last = String::new();
    for (jobs, fast) in [(jobs, true), (jobs.clamp(1, 2), false)] {
        let mut command = std::process::Command::new(tools::translator());
        command.arg("--batch").arg(input).arg("--out").arg(&stage);
        command.args(["--jobs", &jobs.to_string(), "--host", platform::HARNESS_HOST, "--no-val"]);
        command.env("DOTNET_gcServer", if fast { "1" } else { "0" });
        let run = Run { job, priority, stop_file: None, limit: None };
        // "  <n>/<count>  <s> s" every 500 blocks
        let ended = run.tool(command, |line| match line.trim().split_once('/').and_then(|(n, _)| n.parse().ok()) {
            Some(n) => {
                progress(n);
                false
            }
            None => true,
        });
        match ended {
            Ok(ended) if ended.success => return commit(game_dir, &stage, compact),
            Ok(ended) => last = ended.last,
            Err(e) => {
                if e.is_stopped() && stage.join("results.tsv").is_file() {
                    commit(game_dir, &stage, compact)?;
                }
                return Err(e);
            }
        }
    }
    Err(failed(last))
}

/// The SPIR-V goes into the cache first and the rows last: a row is what makes a block count as done.
fn commit(game_dir: &Path, stage: &Path, compact: bool) -> Result<usize> {
    let (header, rows) = read_tsv(&stage.join("results.tsv")).map_err(failed)?;
    let spirv = game_dir.join(SPIRV);
    std::fs::create_dir_all(&spirv).map_err(failed)?;
    if compact {
        let hashes: Vec<String> = rows.iter().map(|r| column(r, 0).into()).collect();
        archive::compact(game_dir, Some(stage), Some(&hashes), &AtomicBool::new(false), |_, _| ()).map_err(failed)?;
    } else {
        for entry in std::fs::read_dir(stage).map_err(failed)?.flatten() {
            if entry.path().extension().is_some_and(|e| e == "spv") {
                std::fs::rename(entry.path(), spirv.join(entry.file_name())).map_err(failed)?;
            }
        }
    }
    append_rows(&spirv.join("results.tsv"), &header, &rows).map_err(failed)?;
    let _ = std::fs::remove_dir_all(stage);
    Ok(rows.len())
}

fn append_rows(results: &Path, header: &str, rows: &[String]) -> std::io::Result<()> {
    let new = results.metadata().map_or(true, |m| m.len() == 0);
    let mut text = if new { format!("{header}\n") } else { String::new() };
    for row in rows {
        text = text + row + "\n";
    }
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
        assert_eq!(commit(&dir, &stage, true).unwrap(), 1);
        assert_eq!(archive::Archive::open(&dir).read(hash).unwrap(), [1; 64]);
        assert_eq!(read_tsv(&dir.join(SPIRV).join("results.tsv")).unwrap().1, [format!("{hash}\tok")]);
        assert!(!stage.exists());
    }

    #[test]
    fn a_moved_folder_of_the_same_game_keeps_its_cache() {
        let source = Source { romfs: Path::new("b"), romfs_base: None, main: Path::new("m"), build: "x".into() };
        assert!(source.made(&Marker { romfs: "a".into(), build: "x".into(), ..Marker::default() }));
        assert!(source.made(&Marker { romfs: "b".into(), ..Marker::default() }));
        assert!(!source.made(&Marker { romfs: "a".into(), ..Marker::default() }));
    }
}
