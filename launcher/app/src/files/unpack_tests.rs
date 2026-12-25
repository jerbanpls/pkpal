// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors

use super::*;
use std::result::Result;
use sha2::Digest;

/// A package of files held in memory: (program, exefs, romfs) and add-ons, every file a byte string.
#[derive(Default)]
pub struct Mem {
    pub files: Vec<Vec<u8>>,
    pub progs: Vec<(Program, Vec<(String, usize)>, Vec<(String, usize)>)>,
    pub aoc: Vec<(u64, Vec<(String, usize)>)>,
}

impl Mem {
    pub fn add(&mut self, bytes: &[u8]) -> usize {
        self.files.push(bytes.to_vec());
        self.files.len() - 1
    }
}

impl Package for Mem {
    fn label(&self) -> &'static str {
        ".nup"
    }
    fn stamp(&self) -> String {
        "mem:1".into()
    }
    fn programs(&self) -> Vec<Program> {
        self.progs.iter().map(|p| p.0).collect()
    }
    fn exefs(&self, p: &Program) -> Result<Vec<(String, usize)>, String> {
        Ok(self.progs[p.id].1.clone())
    }
    fn romfs(&self, p: &Program) -> Result<BTreeMap<String, usize>, String> {
        Ok(self.progs[p.id].2.iter().cloned().collect())
    }
    fn add_ons(&self) -> Result<Vec<(u64, Vec<(String, usize)>)>, String> {
        Ok(self.aoc.clone())
    }
    fn size(&self, file: usize) -> u64 {
        self.files[file].len() as u64
    }
    fn sha256(&self, file: usize) -> [u8; 32] {
        Sha256::digest(&self.files[file]).into()
    }
    fn read(&mut self, file: usize, name: &str, w: &mut dyn Write, _: &dyn Fn() -> bool) -> Result<(), String> {
        w.write_all(&self.files[file]).map_err(|e| format!("Cannot write {}: {}", name, e))
    }
}

/// An NSO header with `build` as its build ID, as dump::main_build_id reads it.
pub fn nso(build: u8) -> Vec<u8> {
    let mut v = vec![0u8; 0x60];
    v[..4].copy_from_slice(b"NSO0");
    v[0x40..0x54].fill(build);
    v
}

pub fn temp(tag: &str) -> PathBuf {
    let d = std::env::temp_dir().join(format!("pkp-unpack-{}-{}", tag, std::process::id()));
    let _ = fs::remove_dir_all(&d);
    d
}

fn game() -> Mem {
    let mut m = Mem::default();
    let (old, new, data, dlc) = (m.add(&nso(1)), m.add(&nso(2)), m.add(b"data"), m.add(b"dlc"));
    m.progs.push((Program { update: false, version: 0, id: 0 }, vec![("main".into(), old)], vec![("a/old.bin".into(), data)]));
    m.progs.push((Program { update: true, version: 7, id: 1 }, vec![("main".into(), new)], vec![("a/b.bin".into(), data)]));
    m.aoc.push((0x0400A3A01EE4D001, vec![("sub/a.bin".into(), dlc)]));
    m
}

#[test]
fn the_wanted_build_is_unpacked_with_its_add_ons() {
    let out = temp("run");
    let want = "02".repeat(20);
    let want = [want];
    let got = run(&mut game(), &out, &mut |_, _, _| {}, &|| false, Some(&want), &|_| None).map_err(crate::Error::from).unwrap();
    assert_eq!(got, out);
    assert_eq!(fs::read(out.join("updates/7/romfs/a/b.bin")).unwrap(), b"data");
    assert!(out.join("base/exefs/main").is_file(), "every program's exefs is written for the version check");
    assert!(!out.join("base/romfs").exists(), "only the chosen program's romfs is written");
    assert_eq!(fs::read(out.join("aoc/0400A3A01EE4D001/romfs/sub/a.bin")).unwrap(), b"dlc");
    assert_eq!(fs::read_to_string(out.join(".nup_done")).unwrap(), "mem:1");
    assert!(!out.join(".unpacking").exists());
    // a finished unpack of the same package is reused: nothing is read again
    let mut empty = Mem::default();
    assert_eq!(run(&mut empty, &out, &mut |_, _, _| {}, &|| false, Some(&want), &|_| None).map_err(crate::Error::from).unwrap(), out);
    let _ = fs::remove_dir_all(&out);
}

#[test]
fn a_wrong_version_a_full_disk_and_a_foreign_folder_are_refused() {
    let out = temp("refuse");
    let e = run(&mut game(), &out, &mut |_, _, _| {}, &|| false, Some(&["ff".to_string()]), &|_| None).map_err(crate::Error::from).unwrap_err();
    assert!(e.key == "files.other_game" && e.detail.contains("update 7 (build 0202"), "{e:?}");
    let e = run(&mut game(), &out, &mut |_, _, _| {}, &|| false, None, &|_| Some(0)).map_err(crate::Error::from).unwrap_err();
    assert_eq!(e.key, "files.no_room");
    let e = run(&mut game(), &out, &mut |_, _, _| {}, &|| true, None, &|_| None).map_err(crate::Error::from).unwrap_err();
    assert!(e.is_stopped());
    let _ = fs::remove_dir_all(&out);
    fs::create_dir_all(&out).unwrap();
    fs::write(out.join("mine.txt"), "x").unwrap();
    let e = run(&mut game(), &out, &mut |_, _, _| {}, &|| false, None, &|_| None).map_err(crate::Error::from).unwrap_err();
    assert_eq!(e.key, "files.foreign");
    let _ = fs::remove_dir_all(&out);
}

#[test]
fn a_file_that_differs_from_its_record_is_refused() {
    struct Lying(Mem);
    impl Package for Lying {
        fn label(&self) -> &'static str { ".nup" }
        fn stamp(&self) -> String { self.0.stamp() }
        fn programs(&self) -> Vec<Program> { self.0.programs() }
        fn exefs(&self, p: &Program) -> Result<Vec<(String, usize)>, String> { self.0.exefs(p) }
        fn romfs(&self, p: &Program) -> Result<BTreeMap<String, usize>, String> { self.0.romfs(p) }
        fn add_ons(&self) -> Result<Vec<(u64, Vec<(String, usize)>)>, String> { self.0.add_ons() }
        fn size(&self, file: usize) -> u64 { self.0.size(file) }
        fn sha256(&self, _: usize) -> [u8; 32] { [0; 32] }
        fn read(&mut self, file: usize, name: &str, w: &mut dyn Write, c: &dyn Fn() -> bool) -> Result<(), String> { self.0.read(file, name, w, c) }
    }
    let out = temp("lying");
    let e = run(&mut Lying(game()), &out, &mut |_, _, _| {}, &|| false, None, &|_| None).map_err(crate::Error::from).unwrap_err();
    assert!(e.detail.contains("does not match its checksum"), "{e:?}");
    assert!(!out.join("updates/7/exefs/main").exists() && !out.join("updates/7/exefs/main.part").exists());
    let _ = fs::remove_dir_all(&out);
}

#[test]
fn a_replaced_game_that_could_not_all_be_removed_does_not_block_the_next() {
    let dir = temp("swap");
    let (new, out, old) = (dir.join("nup_dump.new"), dir.join("nup_dump"), dir.join("nup_dump.old"));
    let fill = |folder: &Path, marker: &str| {
        fs::create_dir_all(folder).unwrap();
        fs::write(folder.join("rest"), "x").unwrap();
        fs::write(folder.join(marker), "x").unwrap();
    };
    for left in [Target::DONE, Target::UNPACKING] {
        fill(&old, left);
        fill(&out, Target::DONE);
        fill(&new, Target::DONE);
        swap(&new, &out).map_err(crate::Error::from).unwrap();
        assert!(out.join(Target::DONE).is_file() && !new.exists() && !old.exists(), "{left}");
    }
    // one that nobody marked is not ours
    fill(&old, "mine.txt");
    fill(&new, Target::DONE);
    assert_eq!(swap(&new, &out).map_err(crate::Error::from).unwrap_err().key, "files.foreign");
    assert!(old.join("mine.txt").is_file() && out.join(Target::DONE).is_file() && new.join(Target::DONE).is_file());
    let _ = fs::remove_dir_all(&dir);
}

#[cfg(unix)]
#[test]
fn what_cannot_be_removed_keeps_its_marker() {
    use std::os::unix::fs::PermissionsExt;
    let out = temp("clear");
    let held = out.join("a");
    fs::create_dir_all(&held).unwrap();
    fs::write(held.join("b"), "x").unwrap();
    fs::write(out.join(Target::DONE), "x").unwrap();
    fs::set_permissions(&held, fs::Permissions::from_mode(0o555)).unwrap();
    assert!(Target(out.clone()).remove().is_err());
    assert!(out.join(Target::UNPACKING).is_file());
    fs::set_permissions(&held, fs::Permissions::from_mode(0o755)).unwrap();
    assert!(Target(out.clone()).remove().is_ok() && !out.exists());
}
