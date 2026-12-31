// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
//! Whether a save that is about to take the live one's place is whole. Only a damaged or half-copied one is refused: a newer version
//! of the game, or a mod, may have written what this launcher does not know, and that is taken as it is and named in the log.

use crate::{log, Error, Explain, Result};
use flate2::{Decompress, FlushDecompress, Status};
use std::collections::BTreeSet;
use std::fs;
use std::io;
use std::path::Path;

/// The files with the game's progress start with this, then the version of their layout.
const MAGIC: u32 = 0x3122_7687;
const VERSION_AT: usize = 4;
/// Where the compressed data ends.
const END_AT: usize = 0x10;
const COMMON: &str = "CMNDAT.BIN";
/// Where the compressed data starts (runtime/games/pkp/core/pkp_save_uuid.cpp).
const COMMON_START: usize = 0x130;
const TOWN_START: usize = 0x124;
const COMMON_VERSIONS: [u32; 4] = [0x200_0046, 0x200_00b1, 0x200_017d, 0x200_0258];
const TOWN_VERSIONS: [u32; 7] = [0x300_004b, 0x300_004c, 0x300_004d, 0x300_004e, 0x300_00ba, 0x300_018b, 0x300_025d];
/// The system file is as long as this at least: it holds the player's id at 0x61.
const SYSTEM: &str = "S00/SYDAT.BIN";
const SYSTEM_BYTES: u64 = 0x71;

fn word(data: &[u8], at: usize) -> u32 {
    data.get(at..at + 4).map_or(0, |b| u32::from_le_bytes([b[0], b[1], b[2], b[3]]))
}

/// Whether `stream` holds one zlib stream to its end; what it unpacks to is dropped.
fn unpacks(stream: &[u8]) -> bool {
    let mut zlib = Decompress::new(true);
    let mut out = vec![0; 1 << 16];
    loop {
        let before = (zlib.total_in(), zlib.total_out());
        match zlib.decompress(&stream[before.0 as usize..], &mut out, FlushDecompress::None) {
            Ok(Status::StreamEnd) => return true,
            Ok(_) if (zlib.total_in(), zlib.total_out()) != before => {}
            _ => return false,
        }
    }
}

/// The version of the player's own file, or what is wrong with it.
fn common(data: &[u8]) -> std::result::Result<u32, &'static str> {
    let end = word(data, END_AT) as usize;
    if data.len() < COMMON_START || word(data, 0) != MAGIC {
        Err("it does not start as a save does")
    } else if end <= COMMON_START || end > data.len() {
        Err("it ends too early")
    } else if !unpacks(&data[COMMON_START..end]) {
        Err("its data does not unpack")
    } else {
        Ok(word(data, VERSION_AT))
    }
}

/// The same for a town's file. Its length only: its data is not unpacked here.
fn town(data: &[u8]) -> std::result::Result<u32, &'static str> {
    if data.len() < TOWN_START || (word(data, 0) == MAGIC && word(data, END_AT) as usize > data.len()) {
        Err("it ends too early")
    } else {
        Ok(word(data, VERSION_AT))
    }
}

/// None: the file is not there.
fn look(save: &Path, part: &str, name: &str) -> Result<Option<bool>> {
    let data = match fs::read(save.join(part).join(name)) {
        Ok(data) => data,
        Err(e) if e.kind() == io::ErrorKind::NotFound => return Ok(None),
        Err(e) => return Err(Error::new("players.import_failed").detail(e)),
    };
    let (seen, known) = if name == COMMON { (common(&data), &COMMON_VERSIONS[..]) } else { (town(&data), &TOWN_VERSIONS[..]) };
    match seen {
        Ok(version) if !known.contains(&version) => log::line("save", &format!("import: {part}/{name} has version {version:#010x}, unknown here; taken as it is")),
        Ok(_) => {}
        Err(why) => log::line("save", &format!("import: {part}/{name} is damaged: {why}")),
    }
    Ok(Some(seen.is_ok()))
}

/// Refuses a staged save with a damaged file. `B00` is the game's own copy of `G00`: a file that is whole in one of them
/// is enough. A file that is not there is no error.
pub(super) fn whole(save: &Path) -> Result<()> {
    let mut names = BTreeSet::new();
    for part in ["G00", "B00"] {
        for entry in fs::read_dir(save.join(part)).into_iter().flatten().flatten() {
            let name = entry.file_name().to_string_lossy().into_owned();
            if name == COMMON || (name.starts_with("STGDAT") && name.ends_with(".BIN")) {
                names.insert(name);
            }
        }
    }
    let damaged = |file: &str| Err(Error::new("players.import_damaged").with("file", file));
    for name in names {
        match (look(save, "G00", &name)?, look(save, "B00", &name)?) {
            (Some(false), Some(true)) | (Some(true), Some(false)) => log::line("save", &format!("import: {name} is taken, its other copy is whole")),
            (Some(false), _) => return damaged(&format!("G00/{name}")),
            (None, Some(false)) => return damaged(&format!("B00/{name}")),
            _ => {}
        }
    }
    let system = save.join(SYSTEM);
    if system.is_file() && fs::metadata(&system).or_error("players.import_failed")?.len() < SYSTEM_BYTES {
        return damaged(SYSTEM);
    }
    Ok(())
}
