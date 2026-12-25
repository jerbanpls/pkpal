// SPDX-License-Identifier: GPL-3.0-or-later
// Carried from the Recompia launcher; its authors keep their copyright (LICENSE, CREDITS.md).
//! The shader archive: every translated shader in a few compressed files instead of ~99,000 loose `<hash>.spv` files.
//!
//! `shader_cache/spirv.archive/NNNNNN.pack` (beside `shader_cache/spirv`, like the runtime's preload pack) are segments in the
//! layout of the runtime's preload pack (runtime nvn_shaders.cpp, "the preload pack" and "the shader archive"): a 32-byte header,
//! one zstd frame per shader, then an index of 40-byte entries. The runtime reads them; this file writes them and reads them back
//! for the launcher's own checks.
//!
//! Rules both sides keep:
//!   - a higher segment number wins when a hash is in two segments;
//!   - a loose `<hash>.spv` in `shader_cache/spirv` wins over the archive (a shader translated again is written there and used at once);
//!   - `results.tsv` stays a loose file: it is what makes a shader count as translated.
//!
//! A segment is written as `.pack.tmp`, flushed, then renamed, and loose files are only deleted after that: a crash leaves either the
//! loose file or the archived copy, never neither.
//!
//! The layout on disk is fixed: the game reads it.

use std::collections::HashMap;
use std::fs;
use std::io::{Read, Seek, SeekFrom, Write};
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicBool, Ordering};

/// The archive folder, in the game folder.
pub const ARCHIVE_REL: &str = "shader_cache/spirv.archive";
/// Where loose files live (shaders.rs SPIRV).
const SPIRV_REL: &str = "shader_cache/spirv";
/// zstd level. Decompression speed is the same at every level, so the game reads the archive as fast at 6 as at 12; the level only
/// costs the launcher time when it writes, and time there is the player's (a Steam Deck or a laptop far more than a desktop). Measured
/// on 166 MB of the 2.0.1 corpus, one thread: level 12 and 9 both give 3.968x, level 6 gives 3.932x at 121 MB/s against 29 MB/s, level 3
/// gives 3.760x at 230 MB/s. Level 6 is 0.9 % bigger than 12 for 4x the speed, so that is the level.
pub const LEVEL: i32 = 6;
/// A segment is closed at this much SPIR-V (or SEGMENT_MAX shaders): big enough that the game opens a few dozen files, small enough that
/// a pause loses little work.
const SEGMENT_RAW: u64 = 512 << 20;
const SEGMENT_MAX: usize = 4000;

const MAGIC: &[u8; 8] = b"NXSPACK1";
const VERSION: u32 = 1;
const HEADER: u64 = 32;
const ENTRY: u64 = 40;
const MAX_SHADER: u32 = 64 << 20;

#[derive(Clone, Copy)]
#[cfg_attr(not(test), allow(dead_code))]
struct Entry {
    seg: usize,
    offset: u64,
    csize: u32,
    usize: u32,
}

/// What is in the archive. `open` reads only the segments' indexes.
#[derive(Default)]
pub struct Archive {
    segs: Vec<PathBuf>,
    map: HashMap<String, Entry>,
    /// bytes on disk (all segments) and the SPIR-V they hold (the newest copy of each shader)
    pub disk_bytes: u64,
    pub raw_bytes: u64,
}

pub fn archive_dir(game_dir: &Path) -> PathBuf {
    game_dir.join(ARCHIVE_REL)
}

/// The segment files in order: (number, path).
fn segments(dir: &Path) -> Vec<(u32, PathBuf)> {
    let mut out: Vec<(u32, PathBuf)> = fs::read_dir(dir)
        .map(|rd| {
            rd.filter_map(Result::ok)
                .filter_map(|e| {
                    let name = e.file_name().to_string_lossy().to_string();
                    let num = name.strip_suffix(".pack").filter(|n| n.len() == 6 && n.bytes().all(|b| b.is_ascii_digit()))?;
                    Some((num.parse().ok()?, e.path()))
                })
                .collect()
        })
        .unwrap_or_default();
    out.sort();
    out
}

/// True when the game folder has an archive with at least one segment.
pub fn exists(game_dir: &Path) -> bool {
    !segments(&archive_dir(game_dir)).is_empty()
}

fn u32_at(b: &[u8], at: usize) -> u32 {
    u32::from_le_bytes(b[at..at + 4].try_into().unwrap())
}
fn u64_at(b: &[u8], at: usize) -> u64 {
    u64::from_le_bytes(b[at..at + 8].try_into().unwrap())
}

/// One index entry: (hash, offset, csize, usize).
type IndexEntry = (String, u64, u32, u32);

/// The index of one segment and where its data ends, or None if the file is not a segment.
fn read_index(path: &Path) -> Option<(Vec<IndexEntry>, u64)> {
    let mut f = fs::File::open(path).ok()?;
    let size = f.metadata().ok()?.len();
    let mut h = [0u8; HEADER as usize];
    f.read_exact(&mut h).ok()?;
    let (count, index) = (u32_at(&h, 12) as u64, u64_at(&h, 16));
    if &h[..8] != MAGIC || u32_at(&h, 8) != VERSION || count > 1_000_000 || index < HEADER || index + count * ENTRY != size {
        return None;
    }
    let mut idx = vec![0u8; (count * ENTRY) as usize];
    f.seek(SeekFrom::Start(index)).ok()?;
    f.read_exact(&mut idx).ok()?;
    let mut out = Vec::with_capacity(count as usize);
    for e in idx.as_chunks::<{ ENTRY as usize }>().0 {
        let (offset, csize, usize) = (u64_at(e, 24), u32_at(e, 32), u32_at(e, 36));
        if offset < HEADER || csize == 0 || offset + csize as u64 > index || usize == 0 || usize % 4 != 0 || usize > MAX_SHADER {
            continue;
        }
        out.push((String::from_utf8_lossy(&e[..16]).to_string(), offset, csize, usize));
    }
    Some((out, index))
}

impl Archive {
    /// Reads every segment's index. An unreadable segment is skipped, as the runtime does.
    pub fn open(game_dir: &Path) -> Archive {
        let mut a = Archive::default();
        for (_, path) in segments(&archive_dir(game_dir)) {
            let Some((entries, data_end)) = read_index(&path) else { continue };
            let seg = a.segs.len();
            a.segs.push(path);
            a.disk_bytes += data_end + entries.len() as u64 * ENTRY;
            for (hash, offset, csize, usize) in entries {
                a.map.insert(hash, Entry { seg, offset, csize, usize });
            }
        }
        a.raw_bytes = a.map.values().map(|e| e.usize as u64).sum();
        a
    }

    pub fn contains(&self, hash: &str) -> bool {
        self.map.contains_key(hash)
    }

    /// The shader's SPIR-V bytes.
    #[cfg_attr(not(test), allow(dead_code))]
    pub fn read(&self, hash: &str) -> Option<Vec<u8>> {
        let e = *self.map.get(hash)?;
        let mut f = fs::File::open(&self.segs[e.seg]).ok()?;
        f.seek(SeekFrom::Start(e.offset)).ok()?;
        let mut comp = vec![0u8; e.csize as usize];
        f.read_exact(&mut comp).ok()?;
        zstd::bulk::decompress(&comp, e.usize as usize).ok().filter(|b| b.len() == e.usize as usize)
    }
}

/// True when the shader has a translation: a loose `<hash>.spv` or an archived copy.
pub fn has_translation(spirv: &Path, archive: &Archive, hash: &str) -> bool {
    archive.contains(hash) || spirv.join(format!("{}.spv", hash)).is_file()
}

/// Reads `names` (hashes) from `spirv` on every core, in order. A file that cannot be read gives None.
fn read_all(spirv: &Path, names: &[String], threads: usize) -> Vec<Option<Vec<u8>>> {
    let per = names.len().div_ceil(threads).max(1);
    let parts: Vec<Vec<Option<Vec<u8>>>> = std::thread::scope(|s| {
        let handles: Vec<_> = names
            .chunks(per)
            .map(|part| s.spawn(move || part.iter().map(|h| fs::read(spirv.join(format!("{}.spv", h))).ok()).collect::<Vec<_>>()))
            .collect();
        handles.into_iter().map(|h| h.join().unwrap_or_default()).collect()
    });
    let mut out: Vec<Option<Vec<u8>>> = parts.into_iter().flatten().collect();
    out.truncate(names.len());
    out.resize_with(names.len(), || None);
    out
}

/// Compresses `items` (hash, SPIR-V) on every core and writes them as the next segment. Returns the segment's size on disk.
fn write_segment(dir: &Path, items: &[(String, Vec<u8>)], threads: usize) -> Result<u64, String> {
    fs::create_dir_all(dir).map_err(|e| format!("cannot create {}: {}", dir.display(), e))?;
    let threads = threads.clamp(1, 16);
    let per = items.len().div_ceil(threads).max(1);
    let mut frames: Vec<Result<Vec<u8>, String>> = std::thread::scope(|s| {
        // One compressor per thread, reused for its whole part: `zstd::bulk::compress` builds a context, and its match-finder
        // tables, for every call, which on 99,012 blocks of 263 KB is real work spent on setup rather than compression.
        let parts: Vec<_> = items.chunks(per).map(|part| s.spawn(move || {
            match zstd::bulk::Compressor::new(LEVEL) {
                Ok(mut c) => part.iter().map(|(_, raw)| c.compress(raw).map_err(|e| e.to_string())).collect::<Vec<_>>(),
                Err(e) => vec![Err(e.to_string()); part.len()],
            }
        })).collect();
        parts.into_iter().flat_map(|p| p.join().unwrap_or_else(|_| vec![Err("a compression thread failed".into())])).collect()
    });
    // Every item needs its frame, or the zip below would quietly drop the tail of the segment.
    if frames.len() < items.len() {
        frames.resize_with(items.len(), || Err("a compression thread failed".into()));
    }
    let next = segments(dir).last().map_or(1, |(n, _)| n + 1);
    let fin = dir.join(format!("{:06}.pack", next));
    let tmp = dir.join(format!("{:06}.pack.tmp", next));
    let werr = |e: std::io::Error| format!("cannot write {}: {}", tmp.display(), e);
    let mut f = std::io::BufWriter::with_capacity(8 << 20, fs::File::create(&tmp).map_err(werr)?);
    f.write_all(&[0u8; HEADER as usize]).map_err(werr)?;
    let mut off = HEADER;
    let mut index = Vec::with_capacity(items.len() * ENTRY as usize);
    for ((hash, raw), frame) in items.iter().zip(frames) {
        let frame = frame.map_err(|e| format!("cannot compress shader {}: {}", hash, e))?;
        f.write_all(&frame).map_err(werr)?;
        let mut name = [0u8; 16];
        name.copy_from_slice(&hash.as_bytes()[..16]);
        index.extend_from_slice(&name);
        index.extend_from_slice(&0u64.to_le_bytes()); // line_hash: not used by the archive
        index.extend_from_slice(&off.to_le_bytes());
        index.extend_from_slice(&(frame.len() as u32).to_le_bytes());
        index.extend_from_slice(&(raw.len() as u32).to_le_bytes());
        off += frame.len() as u64;
    }
    f.write_all(&index).map_err(werr)?;
    let mut head = Vec::with_capacity(HEADER as usize);
    head.extend_from_slice(MAGIC);
    head.extend_from_slice(&VERSION.to_le_bytes());
    head.extend_from_slice(&(items.len() as u32).to_le_bytes());
    head.extend_from_slice(&off.to_le_bytes());
    head.extend_from_slice(&0u64.to_le_bytes());
    let mut f = f.into_inner().map_err(|e| werr(e.into_error()))?;
    f.seek(SeekFrom::Start(0)).map_err(werr)?;
    f.write_all(&head).map_err(werr)?;
    // on the disk before the rename, and the rename before any loose file is deleted
    f.sync_all().map_err(werr)?;
    drop(f);
    fs::rename(&tmp, &fin).map_err(|e| format!("cannot rename {}: {}", tmp.display(), e))?;
    Ok(off + items.len() as u64 * ENTRY)
}

/// A loose file the archive takes: `<16 hex digits>.spv`.
fn loose_hash(name: &str) -> Option<&str> {
    let h = name.strip_suffix(".spv")?;
    (h.len() == 16 && h.bytes().all(|b| b.is_ascii_hexdigit())).then_some(h)
}

/// The loose shader hashes in `dir`, without a stat per file: `compact` only needs the names, and a card with a slow 4 KiB queue
/// makes 99,000 of those cost real time.
fn loose_hashes_in(dir: &Path) -> Vec<String> {
    fs::read_dir(dir)
        .map(|rd| {
            rd.filter_map(Result::ok)
                .filter_map(|e| loose_hash(&e.file_name().to_string_lossy()).map(str::to_string))
                .collect()
        })
        .unwrap_or_default()
}

/// The loose shader files: (hash, size).
pub fn loose_files(game_dir: &Path) -> Vec<(String, u64)> {
    let dir = game_dir.join(SPIRV_REL);
    fs::read_dir(&dir)
        .map(|rd| {
            rd.filter_map(Result::ok)
                .filter_map(|e| {
                    let name = e.file_name().to_string_lossy().to_string();
                    let h = loose_hash(&name)?.to_string();
                    Some((h, e.metadata().ok()?.len()))
                })
                .collect()
        })
        .unwrap_or_default()
}

#[derive(Clone, Copy, Default)]
pub struct Moved {
    /// shaders moved into the archive, the SPIR-V they hold, what they take in the archive
    pub shaders: u64,
    pub raw_bytes: u64,
    pub disk_bytes: u64,
    pub seconds: f64,
}

/// Moves the loose files whose hash is in `only` (None: every loose file) into new segments, deleting each after its segment is on disk.
/// `src`: where the loose files are (None: `shader_cache/spirv`), which Set up points at its stage so a fresh translation is archived
/// without being written to the game folder first. `progress(done, total)`. Stops between shaders when `cancel` is set (what is moved
/// stays moved). A file that is not valid SPIR-V (empty, not whole words) stays loose. Ok((moved, finished)).
pub fn compact(game_dir: &Path, src: Option<&Path>, only: Option<&[String]>, cancel: &AtomicBool, progress: impl FnMut(u64, u64)) -> Result<(Moved, bool), String> {
    let threads = super::guard::jobs_on(super::shaders::cpus()).clamp(1, 16); // the PC stays usable beside it
    compact_with(game_dir, src, only, cancel, threads, progress)
}

/// `compact` on at most `threads` cores. Set up runs it beside the translator (`shaders::run`), which already holds every core, so
/// there the archive step gets the few the translator leaves and the translation never waits for it.
pub fn compact_with(game_dir: &Path, src: Option<&Path>, only: Option<&[String]>, cancel: &AtomicBool, threads: usize, mut progress: impl FnMut(u64, u64)) -> Result<(Moved, bool), String> {
    let t0 = std::time::Instant::now();
    let loose_dir = src.map(Path::to_path_buf).unwrap_or_else(|| game_dir.join(SPIRV_REL));
    let spirv: &Path = &loose_dir;
    let dir = archive_dir(game_dir);
    let mut todo = loose_hashes_in(spirv);
    if let Some(only) = only {
        let want: std::collections::HashSet<&str> = only.iter().map(String::as_str).collect();
        todo.retain(|h| want.contains(h.as_str()));
    }
    // in name order: a pause and a continue walk the same list
    todo.sort();
    let total = todo.len() as u64;
    // The reads are handed out across the cores and run ahead of the segment writer: one `fs::read` after another pays the card's
    // latency 7,000 times per chunk, which on a Steam Deck's SD card is most of the time this function spends.
    let threads = threads.clamp(1, 16);
    let window = threads * 4;
    let mut moved = Moved::default();
    let mut batch: Vec<(String, Vec<u8>)> = Vec::new();
    let mut batch_raw = 0u64;
    let mut done = 0u64;
    progress(0, total);
    let flush = |batch: &mut Vec<(String, Vec<u8>)>, batch_raw: &mut u64, moved: &mut Moved| -> Result<(), String> {
        if batch.is_empty() {
            return Ok(());
        }
        moved.disk_bytes += write_segment(&dir, batch, threads)?;
        // the loose copies go only now that the segment holding them is on disk, and on every core: the unlinks are as slow as the
        // reads were on a card
        let per = batch.len().div_ceil(threads).max(1);
        let spirv_dir: &Path = spirv;
        std::thread::scope(|s| {
            for part in batch.chunks(per) {
                s.spawn(move || {
                    for (h, _) in part {
                        let _ = fs::remove_file(spirv_dir.join(format!("{}.spv", h)));
                    }
                });
            }
        });
        moved.raw_bytes += batch.iter().map(|(_, raw)| raw.len() as u64).sum::<u64>();
        moved.shaders += batch.len() as u64;
        batch.clear();
        *batch_raw = 0;
        Ok(())
    };
    let mut reported = 0u64;
    for part in todo.chunks(window) {
        if cancel.load(Ordering::SeqCst) {
            flush(&mut batch, &mut batch_raw, &mut moved)?;
            moved.seconds = t0.elapsed().as_secs_f64();
            return Ok((moved, false));
        }
        // the window is read in parallel, then taken in list order, so the segments hold the shaders in the same order either way
        let raws = read_all(spirv, part, threads);
        for (h, raw) in part.iter().zip(raws) {
            done += 1;
            let Some(raw) = raw else { continue };
            if raw.is_empty() || raw.len() % 4 != 0 || raw.len() as u64 > MAX_SHADER as u64 {
                continue;
            }
            batch_raw += raw.len() as u64;
            batch.push((h.clone(), raw));
            if batch_raw >= SEGMENT_RAW || batch.len() >= SEGMENT_MAX {
                flush(&mut batch, &mut batch_raw, &mut moved)?;
            }
        }
        if done - reported >= 250 || done == total {
            reported = done;
            progress(done, total);
        }
    }
    flush(&mut batch, &mut batch_raw, &mut moved)?;
    progress(total, total);
    moved.seconds = t0.elapsed().as_secs_f64();
    Ok((moved, true))
}

/// Deletes a `.pack.tmp` a crash left behind.
pub fn clean(game_dir: &Path) {
    if let Ok(rd) = fs::read_dir(archive_dir(game_dir)) {
        for e in rd.filter_map(Result::ok) {
            if e.file_name().to_string_lossy().ends_with(".pack.tmp") {
                let _ = fs::remove_file(e.path());
            }
        }
    }
}
