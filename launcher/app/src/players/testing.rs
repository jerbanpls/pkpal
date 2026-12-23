// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
//! A made-up install, laid out like one of the earlier test builds. No real save is ever read.

use crate::fsutil::{write_atomic, TestDir};
use std::collections::BTreeMap;
use std::path::Path;

/// The built-in user's account folder.
pub const KEY: &str = "010000000000000070636552484e4341";
pub const UID_B: &str = "00112233445566778899aabbccddeeff";
pub const KEY_B: &str = "7766554433221100ffeeddccbbaa9988";

pub fn put(dir: &Path, name: &str, text: &str) {
    write_atomic(&dir.join(name), text.as_bytes()).unwrap();
}

pub fn meta(key: &str) -> String {
    super::account::meta_text(key)
}

pub fn save(dir: &Path, key: &str, text: &str) {
    for part in ["B00", "G00", "S00"] {
        put(dir, &format!("save/account/{key}/{part}/{part}.BIN"), &format!("{text} {part}"));
    }
    put(dir, &format!("save/account/{key}.meta"), &meta(key));
}

/// Set up done, one player, no profiles.
pub fn install(name: &str) -> TestDir {
    let d = TestDir::new(name);
    put(&d, "pkp.ini", "; mine\r\n[fs]\r\nexefs = nup_dump/exefs\r\nromfs = nup_dump/romfs\r\nsave_dir = save\r\n\r\n[pkp]\r\ncamera_aim = 0\r\n");
    put(&d, "controls.ini", "[meta]\ndefaults_rev = 7\n\n[mouse]\nyaw = 0.001\n\n[display]\nvsync = 1\n");
    put(&d, "build/done.json", "{}");
    put(&d, "shader_cache/setup.json", "{}");
    save(&d, KEY, "first");
    d
}

/// Every file below `dir` with its contents.
pub fn all(dir: &Path) -> BTreeMap<String, Vec<u8>> {
    fn walk(dir: &Path, base: &Path, out: &mut BTreeMap<String, Vec<u8>>) {
        for e in std::fs::read_dir(dir).into_iter().flatten().flatten() {
            if e.path().is_dir() {
                walk(&e.path(), base, out);
            } else {
                let name = e.path().strip_prefix(base).unwrap().to_string_lossy().replace('\\', "/");
                out.insert(name, std::fs::read(e.path()).unwrap());
            }
        }
    }
    let mut out = BTreeMap::new();
    walk(dir, dir, &mut out);
    out
}

/// As if the game were running, for this test's thread.
pub fn running(yes: bool) {
    super::PRETEND_RUNNING.set(yes);
}
