// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors

use super::*;
use std::sync::atomic::{AtomicU32, Ordering};

enum Tree {
    Dir(&'static str, Vec<Tree>),
    File(&'static str, &'static [u8], u8),
}
use Tree::{Dir, File as Leaf};

struct Pack {
    id: u64,
    kind: u8,
    flags: u8,
    version: u32,
    exefs: Option<Vec<Tree>>,
    romfs: Option<Vec<Tree>>,
}

fn pack(kind: u8, version: u32, exefs: Option<Vec<Tree>>, romfs: Option<Vec<Tree>>) -> Pack {
    Pack { id: 0x0400_0000_0000_0000 + u64::from(version), kind, flags: 0, version, exefs, romfs }
}

#[derive(Default)]
struct Builder {
    dirs: Vec<[u32; 4]>,
    files: Vec<(u32, u32, u64, u64, u64, [u8; 32], u8)>,
    children: Vec<Node>,
    names: Vec<u8>,
    data: Vec<u8>,
}

impl Builder {
    fn name(&mut self, name: &str) -> (u32, u32) {
        self.names.extend(name.as_bytes());
        ((self.names.len() - name.len()) as u32, name.len() as u32)
    }

    fn dir(&mut self, name: &str, nodes: &[Tree]) -> usize {
        let (at, length) = self.name(name);
        let children: Vec<Node> = nodes
            .iter()
            .map(|n| match n {
                Dir(name, nodes) => Node::Dir(self.dir(name, nodes)),
                Leaf(name, plain, method) => Node::File(self.file(name, plain, *method)),
            })
            .collect();
        self.dirs.push([at, length, self.children.len() as u32, children.len() as u32]);
        self.children.extend(children);
        self.dirs.len() - 1
    }

    fn file(&mut self, name: &str, plain: &[u8], method: u8) -> usize {
        let (at, length) = self.name(name);
        let stored = if method == ZSTD { zstd::encode_all(plain, 3).unwrap() } else { plain.to_vec() };
        let offset = self.data.len() as u64;
        self.data.extend(&stored);
        self.data.resize(self.data.len().next_multiple_of(16), 0);
        self.files.push((at, length, plain.len() as u64, offset, stored.len() as u64, Sha256::digest(plain).into(), method));
        self.files.len() - 1
    }
}

fn build(packs: &[Pack]) -> Vec<u8> {
    let mut b = Builder::default();
    let mut records = Vec::new();
    for p in packs {
        let mut dir = |tree: &Option<Vec<Tree>>| tree.as_ref().map_or(NO_DIR, |t| b.dir("x", t) as u32);
        let (exefs, romfs) = (dir(&p.exefs), dir(&p.romfs));
        let root = b.dir("", &[]) as u32;
        let mut r = p.id.to_le_bytes().to_vec();
        r.extend([root, exefs, romfs, p.version].iter().flat_map(|v| v.to_le_bytes()));
        r.extend([p.kind, p.flags]);
        r.resize(PACKAGE_SIZE, 0);
        records.extend(r);
    }
    let names_at = TABLE_HEAD_SIZE + records.len() + b.dirs.len() * DIR_SIZE + b.files.len() * FILE_SIZE + b.children.len() * CHILD_SIZE;
    let data_at = (HEADER_SIZE + names_at + b.names.len()).next_multiple_of(16) as u64;
    let mut t = TABLE_MAGIC.to_vec();
    t.extend((packs.len() as u32).to_le_bytes());
    t.extend([b.dirs.len(), b.files.len(), names_at, b.names.len(), 0].iter().flat_map(|&v| (v as u64).to_le_bytes()));
    t.extend(records);
    for d in &b.dirs {
        t.extend(d.iter().flat_map(|v| v.to_le_bytes()));
        t.extend([0; 8]);
    }
    for (name, length, size, offset, stored, hash, method) in &b.files {
        t.extend([name, length].iter().flat_map(|v| v.to_le_bytes()));
        t.extend([*size, data_at + offset, *stored].iter().flat_map(|v| v.to_le_bytes()));
        t.extend(hash);
        t.push(*method);
        t.extend([0; 15]);
    }
    for child in &b.children {
        let id = match child {
            Node::Dir(i) => *i,
            Node::File(i) => i + b.dirs.len(),
        };
        t.extend((id as u32).to_le_bytes());
    }
    t.extend(&b.names);

    let mut out = MAGIC.to_vec();
    out.extend([0x80, 0, 1, 0]);
    out.extend([HEADER_SIZE as u64, t.len() as u64].iter().flat_map(|v| v.to_le_bytes()));
    out.extend(Sha256::digest(&t));
    out.extend([data_at, data_at + b.data.len() as u64].iter().flat_map(|v| v.to_le_bytes()));
    out.extend((packs.len() as u32).to_le_bytes());
    out.extend([0; 4]);
    out.extend([0xAB; 16]);
    out.resize(HEADER_SIZE, 0);
    out.extend(t);
    out.resize(data_at as usize, 0);
    out.extend(b.data);
    out
}

/// Makes the table's checksum right again after a change in the table.
fn seal(package: &mut [u8]) {
    let end = HEADER_SIZE + u64_at(package, 0x10) as usize;
    let hash = Sha256::digest(&package[HEADER_SIZE..end]);
    package[0x18..0x38].copy_from_slice(&hash);
}

fn open_bytes(package: &[u8]) -> Result<Reader, String> {
    static NEXT: AtomicU32 = AtomicU32::new(0);
    let path = std::env::temp_dir().join(format!("pkp-nup-{}-{}", std::process::id(), NEXT.fetch_add(1, Ordering::Relaxed)));
    std::fs::write(&path, package).unwrap();
    let file = File::open(&path).unwrap();
    std::fs::remove_file(&path).unwrap();
    open(file)
}

fn refusal(package: &[u8]) -> String {
    open_bytes(package).err().expect("refused")
}

fn content(r: &mut Reader, file: usize) -> Vec<u8> {
    let mut out = Vec::new();
    r.read(file, "f", &mut out, &|| false).unwrap();
    assert_eq!(<[u8; 32]>::from(Sha256::digest(&out)), r.sha256(file));
    assert_eq!(out.len() as u64, r.size(file));
    out
}

fn game() -> Vec<Pack> {
    vec![
        pack(BASE, 0, Some(vec![Leaf("main", b"old", RAW)]), Some(vec![Leaf("same", b"base", ZSTD), Dir("d", vec![Leaf("only", b"b", RAW)])])),
        pack(UPDATE, 7, Some(vec![Leaf("main", b"new", RAW)]), Some(vec![Leaf("same", b"update", ZSTD), Leaf("empty", b"", RAW)])),
        pack(ADD_ON, 9, None, Some(vec![Dir("sub", vec![Leaf("a.bin", b"dlc", ZSTD)])])),
        pack(ADD_ON, 10, Some(vec![]), None),
        pack(3, 11, Some(vec![Leaf("main", b"x", RAW)]), Some(vec![])),
    ]
}

#[test]
fn an_update_lies_over_the_base_and_add_ons_are_the_romfs_of_their_packages() {
    let bytes = build(&game());
    let mut r = open_bytes(&bytes).unwrap();
    assert_eq!(r.stamp(), format!("{}:{}", "ab".repeat(16), bytes.len()));
    let programs = r.programs();
    assert_eq!(programs.iter().map(|p| (p.update, p.version)).collect::<Vec<_>>(), [(false, 0), (true, 7)]);
    let exefs = r.exefs(&programs[1]).unwrap();
    assert_eq!(exefs[0].0, "main");
    assert_eq!(content(&mut r, exefs[0].1), b"new");

    let whole = r.romfs(&programs[1]).unwrap();
    assert_eq!(whole.keys().collect::<Vec<_>>(), ["d/only", "empty", "same"]);
    assert_eq!(content(&mut r, whole["same"]), b"update");
    assert_eq!(content(&mut r, whole["d/only"]), b"b");
    assert_eq!(content(&mut r, whole["empty"]), b"");
    let base = r.romfs(&programs[0]).unwrap();
    assert_eq!(base.keys().collect::<Vec<_>>(), ["d/only", "same"]);
    assert_eq!(content(&mut r, base["same"]), b"base");

    let add_ons = r.add_ons().unwrap();
    assert_eq!(add_ons.len(), 1);
    assert_eq!((add_ons[0].0, add_ons[0].1[0].0.as_str()), (0x0400_0000_0000_0009, "sub/a.bin"));
    assert_eq!(content(&mut r, add_ons[0].1[0].1), b"dlc");
}

#[test]
fn an_update_without_a_base_must_be_marked_or_complete() {
    let update = || pack(UPDATE, 7, Some(vec![]), Some(vec![Leaf("a", b"1234", RAW)]));
    let empty_base = pack(BASE, 0, None, Some(vec![]));
    let r = open_bytes(&build(&[empty_base, update()])).unwrap();
    let program = r.programs()[0];
    assert_eq!(r.romfs(&program).unwrap_err(), NEEDS_BASE);
    let own = r.romfs_of(&r.table.package(program.id)).unwrap();
    assert!(r.is_complete(&own, &[RomfsNeed { files: 9, bytes: 9 }, RomfsNeed { files: 1, bytes: 4 }]));
    assert!(!r.is_complete(&own, &[RomfsNeed { files: 1, bytes: 5 }, RomfsNeed { files: 2, bytes: 4 }]));

    let r = open_bytes(&build(&[Pack { flags: STANDALONE, ..update() }])).unwrap();
    assert_eq!(r.romfs(&r.programs()[0]).unwrap().len(), 1);
}

#[test]
fn a_header_that_cannot_be_right_is_refused() {
    let good = build(&game());
    let with = |at: usize, v: &[u8]| {
        let mut bad = good.clone();
        bad[at..at + v.len()].copy_from_slice(v);
        refusal(&bad)
    };
    assert!(refusal(&good[..0x7F]).contains("too small"));
    assert_eq!(with(0, b"X"), NOT_A_PACKAGE);
    assert_eq!(with(3, &[2]), NOT_A_PACKAGE);
    assert_eq!(with(0x4C, &[1]), NEWER_FORMAT);
    for at in [0x04, 0x08, 0x38, 0x40] {
        assert_eq!(with(at, &[1]), HEADER_MISMATCH, "{at:#x}");
    }
    assert_eq!(with(0x10, &u64::MAX.to_le_bytes()[..7]), HEADER_MISMATCH);
    assert_eq!(with(0x18, &[0; 32]), TABLE_CHECKSUM);
    assert_eq!(refusal(&good[..good.len() - 1]), HEADER_MISMATCH);
    assert_eq!(with(0x48, &[9]), DAMAGED);
    // left to later versions of the format
    for at in [0x06, 0x60] {
        let mut later = good.clone();
        later[at] = 7;
        assert!(open_bytes(&later).is_ok(), "{at:#x}");
    }
}

#[test]
fn no_changed_table_makes_the_reader_panic() {
    let good = build(&game());
    let end = HEADER_SIZE + u64_at(&good, 0x10) as usize;
    for at in HEADER_SIZE..end {
        for v in [0, 1, 0x7F, 0xFF] {
            let mut bad = good.clone();
            bad[at] = v;
            seal(&mut bad);
            let Ok(mut r) = open_bytes(&bad) else { continue };
            let _ = r.add_ons();
            for p in r.programs() {
                let files = r.romfs(&p).unwrap_or_default().into_values().chain(r.exefs(&p).unwrap_or_default().into_iter().map(|f| f.1));
                for f in files.collect::<Vec<_>>() {
                    let mut out = Vec::new();
                    let _ = r.read(f, "f", &mut out, &|| false);
                    assert!(out.len() as u64 <= r.size(f).saturating_add(1));
                }
            }
        }
    }
}

/// `folders` that each hold their successor twice; the last one holds `last`.
fn chain(folders: u32, last: u32) -> Vec<u8> {
    let mut t = TABLE_MAGIC.to_vec();
    t.extend(1u32.to_le_bytes());
    let names_at = TABLE_HEAD_SIZE as u64 + PACKAGE_SIZE as u64 + u64::from(folders) * (DIR_SIZE as u64 + 8);
    t.extend([u64::from(folders), 0, names_at, 1, 0].iter().flat_map(|v| v.to_le_bytes()));
    // one base whose folders are all the first of the chain
    t.resize(TABLE_HEAD_SIZE + PACKAGE_SIZE, 0);
    for i in 0..folders {
        t.extend([0, 1, 2 * i, if i + 1 == folders && last == NO_DIR { 0 } else { 2 }, 0, 0].iter().flat_map(|v| v.to_le_bytes()));
    }
    for i in 0..folders {
        let next = if i + 1 == folders { last } else { i + 1 };
        t.extend([next, next].iter().flat_map(|v| v.to_le_bytes()));
    }
    t.push(b'd');
    let size = (HEADER_SIZE + t.len()).next_multiple_of(16);
    let mut out = build(&[]);
    out.truncate(HEADER_SIZE);
    out[0x10..0x18].copy_from_slice(&(t.len() as u64).to_le_bytes());
    out[0x38..0x40].copy_from_slice(&(size as u64).to_le_bytes());
    out[0x40..0x48].copy_from_slice(&(size as u64).to_le_bytes());
    out[0x48] = 1;
    out.extend(t);
    out.resize(size, 0);
    seal(&mut out);
    out
}

#[test]
fn folders_that_never_end_or_multiply_are_refused() {
    for (folders, last) in [(1, 0), (3, 0), (MAX_DEPTH as u32 + 1, NO_DIR)] {
        let r = open_bytes(&chain(folders, last)).unwrap();
        assert!(r.exefs(&r.programs()[0]).unwrap_err().contains("nested"), "{folders}");
    }
    let r = open_bytes(&chain(40, NO_DIR)).unwrap();
    assert!(r.exefs(&r.programs()[0]).unwrap_err().contains("more files"));
    let r = open_bytes(&chain(5, NO_DIR)).unwrap();
    assert!(r.exefs(&r.programs()[0]).unwrap().is_empty());
}

#[test]
fn a_name_that_leads_elsewhere_is_refused() {
    let r = open_bytes(&build(&[pack(BASE, 0, Some(vec![Leaf("..", b"", RAW)]), None)])).unwrap();
    assert!(r.exefs(&r.programs()[0]).unwrap_err().contains(LABEL));
}

#[test]
fn a_file_that_unpacks_to_more_than_its_size_is_cut() {
    let mut bytes = build(&[pack(BASE, 0, Some(vec![Leaf("main", &[7; 5000], ZSTD)]), None)]);
    let record = HEADER_SIZE + TABLE_HEAD_SIZE + PACKAGE_SIZE + 2 * DIR_SIZE;
    assert_eq!(u64_at(&bytes, record + 8), 5000);
    bytes[record + 8..record + 16].copy_from_slice(&10u64.to_le_bytes());
    seal(&mut bytes);
    let mut r = open_bytes(&bytes).unwrap();
    let mut out = Vec::new();
    r.read(0, "main", &mut out, &|| false).unwrap();
    assert_eq!(out.len(), 11);
}
