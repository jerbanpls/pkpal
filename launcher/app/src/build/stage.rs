// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
//! What a run of the translator with `--one-file` leaves in its folder: every module in `blocks.spv`, and in `blocks.tsv` where each
//! lies (tools/shaders/harness/OutputFile.cs). One file and not thousands: a virus scanner reads every new one.

use super::archive;
use super::translate::{column, read_tsv};
use std::collections::HashSet;
use std::fs::File;
use std::io::{Read, Seek, SeekFrom};
use std::path::Path;

/// Takes the modules of `hashes` into the shader archive of `game_dir`. One that is not whole is left out.
pub(super) fn take(game_dir: &Path, stage: &Path, hashes: &HashSet<String>) -> Result<(), String> {
    let text = |e: std::io::Error| format!("cannot read {}: {e}", stage.display());
    let (_, rows) = read_tsv(&stage.join("blocks.tsv")).map_err(text)?;
    let mut modules = File::open(stage.join("blocks.spv")).map_err(text)?;
    let mut batch = Vec::new();
    let mut held = 0;
    for row in rows.iter().filter(|row| hashes.contains(column(row, 0))) {
        let (Ok(at), Ok(bytes)) = (column(row, 1).parse(), column(row, 2).parse::<usize>()) else { continue };
        if !archive::fits(bytes) {
            continue;
        }
        let mut module = vec![0; bytes];
        modules.seek(SeekFrom::Start(at)).and_then(|_| modules.read_exact(&mut module)).map_err(text)?;
        batch.push((column(row, 0).to_string(), module));
        held += bytes as u64;
        if archive::full(batch.len(), held) {
            archive::add(game_dir, &batch)?;
            (batch, held) = (Vec::new(), 0);
        }
    }
    if batch.is_empty() { Ok(()) } else { archive::add(game_dir, &batch) }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::fsutil::{write_atomic, TestDir};

    #[test]
    fn the_wanted_modules_reach_the_archive_and_a_cut_row_does_not() {
        let dir = TestDir::new("stage");
        let stage = dir.join("stage");
        let name = |n: u8| format!("{n:016x}");
        let rows = format!("hash\toffset\tbytes\n{}\t8\t4\n{}\t0\t8\n{}\t0\t3\n{}\t0", name(1), name(2), name(3), name(4));
        write_atomic(&stage.join("blocks.tsv"), rows.as_bytes()).unwrap();
        write_atomic(&stage.join("blocks.spv"), &[1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3]).unwrap();
        take(&dir, &stage, &[1, 3, 4].map(name).into()).unwrap();
        let kept = archive::Archive::open(&dir);
        assert_eq!(kept.read(&name(1)).unwrap(), [3; 4]);
        assert!([2, 3, 4].iter().all(|n| !kept.contains(&name(*n))));
    }
}
