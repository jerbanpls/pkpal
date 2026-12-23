// SPDX-License-Identifier: GPL-3.0-or-later
// Carried from the Recompia launcher; its authors keep their copyright (LICENSE, CREDITS.md).

use super::*;
use super::super::unpack::tests::{nso, temp};
use super::super::package::Package;
use std::fs;

/// A snapshot to write: its type, version, add-on title id, and files as (path, bytes, compressed).
struct Snap {
    kind: u8,
    version: u32,
    add_on: Option<u64>,
    files: Vec<(&'static str, Vec<u8>, bool)>,
}

#[derive(Default)]
struct Folder {
    dirs: BTreeMap<String, usize>,
    files: BTreeMap<String, u32>,
}

fn pad(v: &mut Vec<u8>, to: usize) {
    v.resize(v.len().div_ceil(to) * to, 0);
}

/// Writes an archive of one application as SPEC.md lays it out (64 KiB chunks), enough of it for this reader.
fn archive(app: u64, snaps: &[Snap]) -> Vec<u8> {
    let mut out = vec![0u8; DATA_START as usize];
    let (mut folders, mut files, mut refs, mut index, mut checks) = (Vec::<Folder>::new(), Vec::new(), Vec::new(), Vec::new(), Vec::new());
    let mut roots = Vec::new();
    for s in snaps {
        roots.push(folders.len() as u32);
        let root = folders.len();
        folders.push(Folder::default());
        for (path, bytes, packed) in &s.files {
            let mut at = root;
            let mut parts: Vec<&str> = path.split('/').collect();
            let leaf = parts.pop().unwrap();
            for p in parts {
                at = match folders[at].dirs.get(p) {
                    Some(&d) => d,
                    None => {
                        folders.push(Folder::default());
                        let d = folders.len() - 1;
                        folders[at].dirs.insert(p.to_string(), d);
                        d
                    }
                };
            }
            folders[at].files.insert(leaf.to_string(), (files.len() / 64) as u32);
            let chunks: Vec<&[u8]> = bytes.chunks(1 << 16).collect();
            files.extend((bytes.len() as u64).to_le_bytes());
            files.extend((refs.len() as u32 / 4).to_le_bytes());
            files.extend((chunks.len() as u32).to_le_bytes());
            files.extend([16u8, 0, 0, 0]);
            files.extend(Sha256::digest(bytes));
            files.extend([0u8; 12]);
            for c in chunks {
                pad(&mut out, 16);
                let stored = if *packed { zstd::bulk::compress(c, 3).unwrap() } else { c.to_vec() };
                refs.extend((index.len() as u32 / 24).to_le_bytes());
                index.extend((out.len() as u64).to_le_bytes());
                index.extend((stored.len() as u32).to_le_bytes());
                index.extend((c.len() as u32).to_le_bytes());
                index.extend([*packed as u8, 0, 0, 0]);
                index.extend((checks.len() as u32 / 4).to_le_bytes());
                for slice in c.chunks(16384) {
                    checks.extend(crc32c(slice).to_le_bytes());
                }
                out.extend(stored);
            }
        }
    }
    let data_size = out.len() as u64 - DATA_START;

    // Manifest: folders, files, entries (each folder's in name order, folders in id order), block references, names
    let (mut dirs, mut entries, mut pool) = (Vec::new(), Vec::new(), Vec::new());
    let names_at = 96 + 16 * folders.len() + files.len();
    let entry_count: usize = folders.iter().map(|f| f.dirs.len() + f.files.len()).sum();
    let pool_at = (names_at + 24 * entry_count + refs.len()).div_ceil(8) * 8;
    for f in &folders {
        let mut kids: Vec<(&String, u8, u32)> = f.dirs.iter().map(|(n, &d)| (n, KIND_DIR, d as u32)).chain(f.files.iter().map(|(n, &i)| (n, KIND_FILE, i))).collect();
        kids.sort();
        dirs.extend((entries.len() as u32 / 24).to_le_bytes());
        dirs.extend((kids.len() as u32).to_le_bytes());
        dirs.extend([0u8; 8]);
        for (name, kind, target) in kids {
            entries.extend((pool_at as u64 + pool.len() as u64).to_le_bytes());
            entries.extend((name.len() as u32).to_le_bytes());
            entries.extend(target.to_le_bytes());
            entries.extend([kind, 0, 0, 0, 0, 0, 0, 0]);
            pool.extend(name.bytes());
        }
    }
    let mut m = b"NXMF".to_vec();
    m.extend([1u8, 0, 96, 0]);
    m.extend([0u8; 8]);
    for n in [folders.len(), files.len() / 64, entry_count, refs.len() / 4] {
        m.extend((n as u32).to_le_bytes());
    }
    for at in [96, 96 + dirs.len(), names_at, names_at + entries.len(), pool_at, pool.len()] {
        m.extend((at as u64).to_le_bytes());
    }
    m.extend([0u8; 16]);
    for part in [&dirs, &files, &entries, &refs] {
        m.extend(part.iter());
    }
    pad(&mut m, 8);
    m.extend(&pool);
    let len = m.len() as u64;
    m[8..16].copy_from_slice(&len.to_le_bytes());

    // Catalog: one application, one program, the snapshots
    let mut c = b"NXCT".to_vec();
    c.extend([1u8, 0, 128, 0]);
    c.extend([0u8; 8]);
    for n in [0u32, 1, 1, snaps.len() as u32, 0, 0, 0, 0] {
        c.extend(n.to_le_bytes());
    }
    for at in [128u64, 208, 272, 0, 0, 0, 272 + 120 * snaps.len() as u64, 0] {
        c.extend(at.to_le_bytes());
    }
    c.extend([0u8; 16]);
    c.extend(app.to_le_bytes());
    c.extend([2u8, 1, 0, 0]);
    for n in [0u32, 1, 0, snaps.len() as u32] {
        c.extend(n.to_le_bytes());
    }
    c.extend([0u8; 52]);
    c.extend(app.to_le_bytes());
    c.extend([0u8; 56]);
    for (s, root) in snaps.iter().zip(&roots) {
        c.extend(if s.add_on.is_some() { ABSENT_PROGRAM } else { 0u32 }.to_le_bytes());
        c.extend([s.kind, if s.add_on.is_some() { FLAG_ADDON_TITLE_ID } else { 0 }, 0, 0]);
        c.extend(s.version.to_le_bytes());
        c.extend(root.to_le_bytes());
        c.extend([0u8; 16]);
        c.extend(s.add_on.unwrap_or(0).to_le_bytes());
        c.extend([0u8; 80]);
    }
    let len = c.len() as u64;
    c[8..16].copy_from_slice(&len.to_le_bytes());

    // the tail, then the header in both pages
    let mut at = Vec::new();
    for part in [&c, &m, &index, &checks] {
        pad(&mut out, 16);
        at.push(out.len() as u64);
        out.extend(part.iter());
    }
    let mut h = MAGIC.to_vec();
    h.extend([0u8, 0, 2, 0]);
    h.extend(256u32.to_le_bytes());
    h.extend([1u8, 0, 0, 0]);
    let blocks = index.len() as u64 / 24;
    let some = |v: u64| if blocks == 0 { 0 } else { v };
    for v in [out.len() as u64, at[0], c.len() as u64, 0, 0, some(DATA_START), data_size, at[1], m.len() as u64, some(at[2]), blocks, some(at[3]), checks.len() as u64] {
        h.extend(v.to_le_bytes());
    }
    h.extend(Sha256::digest(&c));
    h.extend(Sha256::digest(&m));
    h.extend(Sha256::new().chain_update(&index).chain_update(&checks).finalize());
    h.extend(0u64.to_le_bytes());
    h.extend(16384u32.to_le_bytes());
    h.extend([0u8; 24]);
    h.extend(crc32c(&h).to_le_bytes());
    out[..HEADER].copy_from_slice(&h);
    out[PAGE..PAGE + HEADER].copy_from_slice(&h);
    out
}

const ABSENT_PROGRAM: u32 = 0xFFFF_FFFF;
const GAME: u64 = super::super::package::PROGRAM_ID;

fn noise(n: usize) -> Vec<u8> {
    (0..n).map(|i| (i * 31 % 251) as u8).collect()
}

/// A base game and an update that holds the whole game, as nxconvert writes them from extracted files.
fn game() -> Vec<Snap> {
    let big = noise(150_000);
    vec![
        Snap { kind: TYPE_BASE, version: 0, add_on: None, files: vec![("exefs/main", nso(1), false), ("romfs/a/old.bin", b"old".to_vec(), false)] },
        Snap {
            kind: TYPE_UPDATE,
            version: 655360,
            add_on: None,
            files: vec![("exefs/main", nso(2), false), ("exefs/main.npdm", b"META".to_vec(), false), ("romfs/a/big.bin", big, true), ("romfs/empty", Vec::new(), false), ("data/x", b"x".to_vec(), false)],
        },
        Snap { kind: TYPE_DLC, version: 0, add_on: Some(0x0400A3A01EE4D001), files: vec![("romfs/sub/a.bin", b"dlc".to_vec(), true)] },
    ]
}

fn opened(tag: &str, bytes: &[u8]) -> Result<Reader, String> {
    let p = temp(tag).with_extension("nx");
    fs::write(&p, bytes).unwrap();
    let r = open(File::open(&p).unwrap());
    let _ = fs::remove_file(&p);
    r
}

#[test]
fn crc32c_matches_the_standard_check_value() {
    assert_eq!(crc32c(b"123456789"), 0xe306_9283);
}

#[test]
fn an_archive_of_extracted_files_unpacks_like_a_dump_folder() {
    let p = temp("nx-file").with_extension("nx");
    fs::write(&p, archive(GAME, &game())).unwrap();
    let out = temp("nx-out");
    let mut r = open(File::open(&p).unwrap()).unwrap();
    let want = "02".repeat(20);
    super::super::unpack::run(&mut r, &out, &mut |_, _, _| {}, &|| false, Some(std::slice::from_ref(&want)), &|_| None).map_err(crate::Error::from).unwrap();
    let up = out.join("updates/655360");
    assert_eq!(fs::read(up.join("romfs/a/big.bin")).unwrap(), noise(150_000), "three blocks, each its own Zstandard frame");
    assert_eq!(fs::read(up.join("romfs/empty")).unwrap(), b"");
    assert_eq!(fs::read(up.join("exefs/main.npdm")).unwrap(), b"META");
    assert!(!up.join("data").exists() && !out.join("base/romfs").exists());
    assert_eq!(fs::read(out.join("aoc/0400A3A01EE4D001/romfs/sub/a.bin")).unwrap(), b"dlc");
    let _ = fs::remove_dir_all(&out);
    let _ = fs::remove_file(&p);
}

#[test]
fn damage_is_found_when_the_archive_is_opened_or_its_file_is_read() {
    let good = archive(GAME, &game());
    let tail = good.len() - 1;
    let flipped = |at: &[usize]| {
        let mut bad = good.clone();
        at.iter().for_each(|&i| bad[i] ^= 1);
        opened("nx-bad", &bad).map(|_| ())
    };
    // one damaged header page (its magic, its fields, or bytes after it) leaves the other one
    for at in [0, 100, PAGE + 300] {
        assert_eq!(flipped(&[at]), Ok(()), "byte {at}");
    }
    // both pages, or a byte of the block index (the last thing in the file), and the archive is refused
    assert_eq!(flipped(&[100, PAGE + 300]), Err(DAMAGED.to_string()));
    assert_eq!(flipped(&[tail]), Err(DAMAGED.to_string()));
    assert_eq!(opened("nx-short", &good[..tail]).err().unwrap(), DAMAGED);
    assert_eq!(opened("nx-other", &vec![7u8; 9000]).err().unwrap(), NOT_NX);

    // a changed data byte passes the open (blocks are not read then) and fails the file's own checksum
    let mut bad = good.clone();
    bad[DATA_START as usize] ^= 1;
    let p = temp("nx-data").with_extension("nx");
    fs::write(&p, bad).unwrap();
    let out = temp("nx-data-out");
    let e = super::super::unpack::run(&mut open(File::open(&p).unwrap()).unwrap(), &out, &mut |_, _, _| {}, &|| false, None, &|_| None).map_err(crate::Error::from).unwrap_err();
    assert!(e.detail.contains("does not match its checksum: the .nx is damaged"), "{e:?}");
    let _ = fs::remove_dir_all(&out);
    let _ = fs::remove_file(&p);
}

#[test]
fn an_archive_of_nca_packages_is_refused_in_words() {
    let nca = vec![Snap { kind: TYPE_BASE, version: 0, add_on: None, files: vec![("0123456789abcdef.nca", b"NCA3".to_vec(), false)] }];
    assert_eq!(opened("nx-nca", &archive(GAME, &nca)).err().unwrap(), NATIVE);
    // a name that would leave the folder it is unpacked into never gets that far
    let escape = vec![Snap { kind: TYPE_BASE, version: 0, add_on: None, files: vec![("exefs/..", nso(1), false)] }];
    let r = opened("nx-escape", &archive(GAME, &escape)).unwrap();
    assert!(r.exefs(&r.programs()[0]).unwrap_err().contains("cannot be used here"));
}
