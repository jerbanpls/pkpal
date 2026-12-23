// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
//! Reads a .nup package (the public specification "NUP, NX Package Format", github.com/a55uka/nup, SPEC.md): a header, a table of
//! contents and the stored files. `open` checks all of the header and the table, so what comes after may use their numbers as
//! they are; only names and the shape of the folder trees are checked when a tree is listed.
//! The table stays in memory as it is in the file and its records are decoded when they are needed.

use super::dump::{self, RomfsNeed};
use super::package::{checked_name, copy, Package, Program};
use sha2::{Digest, Sha256};
use std::collections::BTreeMap;
use std::fs::File;
use std::io::{BufReader, Read, Seek, SeekFrom, Write};
use std::ops::Range;

/// The format's name and its major version, 1.
pub const MAGIC: &[u8] = b"NUP\x01";
const TABLE_MAGIC: &[u8] = b"TOC\x01";
const LABEL: &str = ".nup";

const HEADER_SIZE: usize = 0x80;
const TABLE_HEAD_SIZE: usize = 0x30;
const PACKAGE_SIZE: usize = 0x40;
const DIR_SIZE: usize = 0x18;
const FILE_SIZE: usize = 0x50;
const CHILD_SIZE: usize = 4;
const STORED_ALIGN: u64 = 16;
/// "This package has no such folder."
const NO_DIR: u32 = u32::MAX;

const BASE: u8 = 0;
const UPDATE: u8 = 1;
const ADD_ON: u8 = 2;
/// Kinds 3 and 4 are named by the specification but hold nothing for us; from 5 on they are unknown.
const KINDS: u8 = 5;
const STANDALONE: u8 = 1;
const RAW: u8 = 0;
const ZSTD: u8 = 1;

const MAX_TABLE_SIZE: u64 = 1 << 30;
// Ceilings against made-up files: chosen, not measured. Real packages hold a handful of packages, about 100,000 files and a few
// levels of folders.
const MAX_PACKAGES: u32 = 4096;
const MAX_LISTED: usize = 1_000_000;
const MAX_LISTED_TEXT: usize = 256 << 20;
const MAX_DEPTH: usize = 64;
const READ_BUFFER: usize = 256 << 10;

const DAMAGED: &str = "The .nup file is damaged or incomplete.";
const NOT_A_PACKAGE: &str = "This is not a .nup package (wrong header).";
const NEWER_FORMAT: &str = "This .nup was made with a newer format than this launcher knows. Update the launcher.";
const HEADER_MISMATCH: &str = "The .nup file is damaged or incomplete (it does not match its header). Download it again.";
const TABLE_CHECKSUM: &str = "The .nup table of contents is damaged (checksum mismatch). Download the file again.";
const NEEDS_BASE: &str = "This update only holds the files it changes and needs the base game, which is not in this .nup. Use a .nup that contains the base game too.";

/// The `N` bytes at `at`, which the caller knows to be there.
fn bytes<const N: usize>(b: &[u8], at: usize) -> [u8; N] {
    let mut out = [0; N];
    out.copy_from_slice(&b[at..at + N]);
    out
}

fn u32_at(b: &[u8], at: usize) -> u32 {
    u32::from_le_bytes(bytes(b, at))
}

fn u64_at(b: &[u8], at: usize) -> u64 {
    u64::from_le_bytes(bytes(b, at))
}

struct Header {
    table_offset: u64,
    table_size: u64,
    table_sha256: [u8; 32],
    data_offset: u64,
    packages: u32,
    id: [u8; 16],
}

impl Header {
    fn parse(h: &[u8; HEADER_SIZE], file_size: u64) -> Result<Header, String> {
        if !h.starts_with(MAGIC) {
            return Err(NOT_A_PACKAGE.into());
        }
        if u32_at(h, 0x4C) != 0 {
            return Err(NEWER_FORMAT.into());
        }
        let header_size = u64::from(u16::from_le_bytes(bytes(h, 0x04)));
        let header = Header {
            table_offset: u64_at(h, 0x08),
            table_size: u64_at(h, 0x10),
            table_sha256: bytes(h, 0x18),
            data_offset: u64_at(h, 0x38),
            packages: u32_at(h, 0x48),
            id: bytes(h, 0x50),
        };
        let sound = header_size >= HEADER_SIZE as u64
            && header.table_offset == header_size
            && header.table_size <= MAX_TABLE_SIZE
            && header.table_offset + header.table_size <= header.data_offset
            && header.data_offset.is_multiple_of(STORED_ALIGN)
            && header.data_offset <= file_size
            && u64_at(h, 0x40) == file_size;
        if !sound {
            return Err(HEADER_MISMATCH.into());
        }
        Ok(header)
    }
}

#[derive(Clone, Copy)]
struct PackageRecord {
    title_id: u64,
    root: u32,
    exefs: u32,
    romfs: u32,
    version: u32,
    kind: u8,
    standalone: bool,
}

#[derive(Clone, Copy)]
struct DirRecord {
    name: (u32, u32),
    first_child: u32,
    children: u32,
}

#[derive(Clone, Copy)]
struct FileRecord {
    name: (u32, u32),
    size: u64,
    offset: u64,
    stored: u64,
    method: u8,
}

enum Node {
    Dir(usize),
    File(usize),
}

/// The table of contents and where its parts are: package records, folder records, file records, the lists of children, names.
struct Table {
    bytes: Vec<u8>,
    packages: usize,
    dirs: usize,
    files: usize,
    dirs_at: usize,
    files_at: usize,
    children: Range<usize>,
    names: Range<usize>,
}

impl Table {
    /// Finds the parts and checks every record. `data`: where in the file the stored files may be.
    fn parse(bytes: Vec<u8>, packages: u32, data: Range<u64>) -> Result<Table, String> {
        let table = Table::layout(bytes, packages).ok_or(DAMAGED)?;
        table.check_packages()?;
        table.check_dirs().ok_or(DAMAGED)?;
        table.check_files(data)?;
        Ok(table)
    }

    /// None when the parts do not fit into the table in their order.
    fn layout(bytes: Vec<u8>, packages: u32) -> Option<Table> {
        let end = bytes.len();
        if end < TABLE_HEAD_SIZE || !bytes.starts_with(TABLE_MAGIC) || u32_at(&bytes, 0x04) != packages {
            return None;
        }
        let number = |at: usize| usize::try_from(u64_at(&bytes, at)).ok();
        let after = |start: usize, count: usize, size: usize| start.checked_add(count.checked_mul(size)?).filter(|&at| at <= end);
        let (packages, dirs, files) = (usize::try_from(packages).ok()?, number(0x08)?, number(0x10)?);
        let dirs_at = after(TABLE_HEAD_SIZE, packages, PACKAGE_SIZE)?;
        let files_at = after(dirs_at, dirs, DIR_SIZE)?;
        let children_at = after(files_at, files, FILE_SIZE)?;
        let names_at = number(0x18)?;
        let names = names_at..after(names_at, number(0x20)?, 1)?;
        if names.start < children_at {
            return None;
        }
        Some(Table { packages, dirs, files, dirs_at, files_at, children: children_at..names.start, names, bytes })
    }

    fn package(&self, i: usize) -> PackageRecord {
        let r = &self.bytes[TABLE_HEAD_SIZE + i * PACKAGE_SIZE..][..PACKAGE_SIZE];
        PackageRecord {
            title_id: u64_at(r, 0x00),
            root: u32_at(r, 0x08),
            exefs: u32_at(r, 0x0C),
            romfs: u32_at(r, 0x10),
            version: u32_at(r, 0x14),
            kind: r[0x18],
            standalone: r[0x19] & STANDALONE != 0,
        }
    }

    fn dir(&self, i: usize) -> DirRecord {
        let r = &self.bytes[self.dirs_at + i * DIR_SIZE..][..DIR_SIZE];
        DirRecord { name: (u32_at(r, 0x00), u32_at(r, 0x04)), first_child: u32_at(r, 0x08), children: u32_at(r, 0x0C) }
    }

    fn file_bytes(&self, i: usize) -> &[u8] {
        &self.bytes[self.files_at + i * FILE_SIZE..][..FILE_SIZE]
    }

    fn file(&self, i: usize) -> FileRecord {
        let r = self.file_bytes(i);
        FileRecord {
            name: (u32_at(r, 0x00), u32_at(r, 0x04)),
            size: u64_at(r, 0x08),
            offset: u64_at(r, 0x10),
            stored: u64_at(r, 0x18),
            method: r[0x40],
        }
    }

    fn all_packages(&self) -> impl Iterator<Item = PackageRecord> + '_ {
        (0..self.packages).map(|i| self.package(i))
    }

    /// The children of a folder: numbers below the count of folders are folders, the others files.
    fn children_of(&self, dir: &DirRecord) -> impl Iterator<Item = Node> + '_ {
        let start = self.children.start + dir.first_child as usize * CHILD_SIZE;
        self.bytes[start..start + dir.children as usize * CHILD_SIZE].as_chunks::<CHILD_SIZE>().0.iter().map(|slot| {
            let id = u32_at(slot, 0) as usize;
            if id < self.dirs { Node::Dir(id) } else { Node::File(id - self.dirs) }
        })
    }

    fn name(&self, (offset, length): (u32, u32)) -> &[u8] {
        &self.bytes[self.names.start + offset as usize..][..length as usize]
    }

    fn name_fits(&self, (offset, length): (u32, u32)) -> bool {
        u64::from(offset) + u64::from(length) <= self.names.len() as u64
    }

    fn check_packages(&self) -> Result<(), String> {
        let is_dir = |i: u32| (i as usize) < self.dirs;
        for p in self.all_packages() {
            if p.kind >= KINDS {
                return Err(format!("This .nup holds a kind of package this launcher does not know ({}).", p.kind));
            }
            if !is_dir(p.root) || ![p.exefs, p.romfs].into_iter().all(|d| d == NO_DIR || is_dir(d)) {
                return Err(DAMAGED.into());
            }
        }
        Ok(())
    }

    /// None when a record is unsound. Every folder has its own part of the list of children, so their counts together fit into
    /// it; without that rule the same children could be checked and listed again and again.
    fn check_dirs(&self) -> Option<()> {
        let slots = (self.children.len() / CHILD_SIZE) as u64;
        let mut used = 0;
        for i in 0..self.dirs {
            let dir = self.dir(i);
            used += u64::from(dir.children);
            if !self.name_fits(dir.name) || used > slots || u64::from(dir.first_child) + u64::from(dir.children) > slots {
                return None;
            }
            for child in self.children_of(&dir) {
                if matches!(child, Node::File(f) if f >= self.files) {
                    return None;
                }
            }
        }
        Some(())
    }

    fn check_files(&self, data: Range<u64>) -> Result<(), String> {
        for i in 0..self.files {
            let f = self.file(i);
            if f.method != RAW && f.method != ZSTD {
                return Err(format!("This .nup stores files in a way this launcher does not know ({}).", f.method));
            }
            let placed = f.stored == 0
                || (f.offset.is_multiple_of(STORED_ALIGN) && f.offset >= data.start && f.offset.checked_add(f.stored).is_some_and(|end| end <= data.end));
            if !placed || !self.name_fits(f.name) || (f.method == RAW && f.stored != f.size) {
                return Err(DAMAGED.into());
            }
        }
        Ok(())
    }

    /// Every file below the folder `dir`: its path from there and its number, in the table's order.
    fn list(&self, dir: u32, limits: &mut Limits) -> Result<Vec<(String, usize)>, String> {
        let mut out = Vec::new();
        if dir != NO_DIR {
            self.walk(dir as usize, "", MAX_DEPTH, limits, &mut out)?;
        }
        Ok(out)
    }

    fn walk(&self, dir: usize, prefix: &str, levels: usize, limits: &mut Limits, out: &mut Vec<(String, usize)>) -> Result<(), String> {
        // a folder that contains itself ends here too
        let levels = levels.checked_sub(1).ok_or("The folders in this .nup are nested too deeply.")?;
        for child in self.children_of(&self.dir(dir)) {
            let name = match child {
                Node::Dir(i) => self.dir(i).name,
                Node::File(i) => self.file(i).name,
            };
            let name = self.name(name);
            limits.take(prefix.len() + name.len())?;
            let name = String::from_utf8_lossy(name);
            let name = checked_name(&name, LABEL)?;
            match child {
                Node::Dir(i) => self.walk(i, &format!("{prefix}{name}/"), levels, limits, out)?,
                Node::File(i) => out.push((format!("{prefix}{name}"), i)),
            }
        }
        Ok(())
    }
}

/// What may still be listed. Folders count as well: some that share folders multiply without a single file in them.
struct Limits {
    entries: usize,
    text: usize,
}

impl Limits {
    fn new() -> Self {
        Limits { entries: MAX_LISTED, text: MAX_LISTED_TEXT }
    }

    fn take(&mut self, text: usize) -> Result<(), String> {
        match (self.entries.checked_sub(1), self.text.checked_sub(text)) {
            (Some(entries), Some(text)) => {
                *self = Limits { entries, text };
                Ok(())
            }
            _ => Err("This .nup lists more files than a game can have.".into()),
        }
    }
}

pub struct Reader {
    file: BufReader<File>,
    stamp: String,
    table: Table,
}

pub fn open(mut file: File) -> Result<Reader, String> {
    let size = file.metadata().map_err(|e| e.to_string())?.len();
    if size < HEADER_SIZE as u64 {
        return Err("This file is too small to be a .nup package.".into());
    }
    let mut head = [0; HEADER_SIZE];
    file.read_exact(&mut head).map_err(|e| e.to_string())?;
    let header = Header::parse(&head, size)?;
    if header.packages == 0 {
        return Err("This .nup holds no packages.".into());
    }
    if header.packages > MAX_PACKAGES {
        return Err(format!("This .nup holds more packages than a game can have ({}).", header.packages));
    }
    file.seek(SeekFrom::Start(header.table_offset)).map_err(|e| e.to_string())?;
    let mut bytes = vec![0; header.table_size as usize];
    file.read_exact(&mut bytes).map_err(|e| e.to_string())?;
    if Sha256::digest(&bytes)[..] != header.table_sha256 {
        return Err(TABLE_CHECKSUM.into());
    }
    let table = Table::parse(bytes, header.packages, header.data_offset..size)?;
    let id: String = header.id.iter().map(|b| format!("{b:02x}")).collect();
    Ok(Reader { file: BufReader::with_capacity(READ_BUFFER, file), stamp: format!("{id}:{size}"), table })
}

impl Reader {
    fn romfs_of(&self, p: &PackageRecord) -> Result<BTreeMap<String, usize>, String> {
        Ok(self.table.list(p.romfs, &mut Limits::new())?.into_iter().collect())
    }

    /// The base game's RomFS. An empty one is none: some packers write a base record without files.
    fn base_romfs(&self) -> Result<Option<BTreeMap<String, usize>>, String> {
        for p in self.table.all_packages().filter(|p| p.kind == BASE) {
            let files = self.romfs_of(&p)?;
            if !files.is_empty() {
                return Ok(Some(files));
            }
        }
        Ok(None)
    }

    fn is_complete(&self, romfs: &BTreeMap<String, usize>, games: &[RomfsNeed]) -> bool {
        let bytes = romfs.values().fold(0u64, |sum, &file| sum.saturating_add(self.size(file)));
        games.iter().any(|game| romfs.len() as u64 >= game.files && bytes >= game.bytes)
    }

    /// Moves to `offset`; what is already in the buffer is kept, so that small files side by side cost one read.
    fn go_to(&mut self, offset: u64) -> std::io::Result<()> {
        let here = self.file.stream_position()?;
        self.file.seek_relative(offset as i64 - here as i64)
    }
}

impl Package for Reader {
    fn label(&self) -> &'static str {
        LABEL
    }

    fn stamp(&self) -> String {
        self.stamp.clone()
    }

    fn programs(&self) -> Vec<Program> {
        self.table
            .all_packages()
            .enumerate()
            .filter(|(_, p)| matches!(p.kind, BASE | UPDATE) && p.exefs != NO_DIR)
            .map(|(id, p)| Program { update: p.kind == UPDATE, version: p.version, id })
            .collect()
    }

    fn exefs(&self, p: &Program) -> Result<Vec<(String, usize)>, String> {
        self.table.list(self.table.package(p.id).exefs, &mut Limits::new())
    }

    fn romfs(&self, p: &Program) -> Result<BTreeMap<String, usize>, String> {
        let package = self.table.package(p.id);
        let own = self.romfs_of(&package)?;
        if package.kind == BASE || package.standalone {
            return Ok(own);
        }
        if let Some(mut whole) = self.base_romfs()? {
            whole.extend(own);
            return Ok(whole);
        }
        if self.is_complete(&own, &dump::supported_romfs()) {
            return Ok(own);
        }
        Err(NEEDS_BASE.into())
    }

    fn add_ons(&self) -> Result<Vec<(u64, Vec<(String, usize)>)>, String> {
        let mut limits = Limits::new();
        self.table
            .all_packages()
            .filter(|p| p.kind == ADD_ON && p.romfs != NO_DIR)
            .map(|p| Ok((p.title_id, self.table.list(p.romfs, &mut limits)?)))
            .collect()
    }

    fn size(&self, file: usize) -> u64 {
        self.table.file(file).size
    }

    fn sha256(&self, file: usize) -> [u8; 32] {
        bytes(self.table.file_bytes(file), 0x20)
    }

    fn read(&mut self, file: usize, name: &str, w: &mut dyn Write, cancel: &dyn Fn() -> bool) -> Result<(), String> {
        let f = self.table.file(file);
        if f.stored == 0 {
            return Ok(());
        }
        let cannot_read = |e: std::io::Error| format!("Cannot read {name} from the {LABEL}: {e}");
        self.go_to(f.offset).map_err(cannot_read)?;
        let stored = (&mut self.file).take(f.stored);
        if f.method == RAW {
            return copy(stored, w, cancel, name, LABEL);
        }
        let plain = zstd::Decoder::with_buffer(stored).map_err(cannot_read)?;
        copy(plain.take(f.size.saturating_add(1)), w, cancel, name, LABEL)
    }
}

#[cfg(test)]
#[path = "nup_tests.rs"]
mod tests;
