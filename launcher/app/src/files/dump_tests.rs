// SPDX-License-Identifier: GPL-3.0-or-later
// Carried from the Recompia launcher; its authors keep their copyright (LICENSE, CREDITS.md).

use super::*;
use std::fs;
use std::path::{Path, PathBuf};

mod build_tests {
    use super::*;

    const JSON: &str = r#"{"title":"t","program_id":"0400A3A01EE4C000","builds":[
        {"id":"300","version":"3.0.0","main_build_id":"AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA","romfs":{"files":2,"bytes":10},"sha256":{}}]}"#;

    /// A dump folder with exefs/ and romfs/ directly in it: a main NSO header whose build ID is `id` (a byte), `files` romfs files.
    fn dump(name: &str, id: u8, files: usize) -> PathBuf {
        let root = std::env::temp_dir().join(format!("pkp-builds-{}-{}", name, std::process::id()));
        let _ = fs::remove_dir_all(&root);
        fs::create_dir_all(root.join("exefs")).unwrap();
        let mut head = vec![0u8; 0x70];
        head[..4].copy_from_slice(b"NSO0");
        head[0x40..0x54].fill(id);
        for f in EXEFS_FILES {
            fs::write(root.join("exefs").join(f), &head).unwrap();
        }
        let marker = ROMFS_MARKER_DIR.iter().fold(root.join("romfs"), |a, b| a.join(b));
        fs::create_dir_all(&marker).unwrap();
        for i in 0..files {
            fs::write(marker.join(format!("f{i}.bin")), [0u8; 5]).unwrap();
        }
        root
    }

    #[test]
    fn the_supported_version_is_accepted_and_named_for_any_other() {
        let builds = parse_builds(JSON).unwrap();
        assert_eq!(builds[0].main_build_id, "aa".repeat(20), "build IDs are compared lower-case");
        assert_eq!(builds[0].romfs, RomfsNeed { files: 2, bytes: 10 });
        assert!(parse_builds(r#"{"builds":[]}"#).is_none() && parse_builds("{}").is_none());
        let (new, old, other) = (dump("new", 0xaa, 2), dump("old", 0xbb, 1), dump("other", 0xcc, 2));
        let rn = scan_need(new.to_str().unwrap(), Some(builds.clone()));
        assert!(rn.chosen.is_some(), "{:?}", rn.errors);
        // 2.0.1a: refused by name, not as an incomplete romfs (it has fewer files than 3.0.0)
        let mut main = fs::read(old.join("exefs").join("main")).unwrap();
        main[0x40..0x54].copy_from_slice(&[0x76, 0xa4, 0x89, 0xf3, 0xbd, 0x36, 0x42, 0xfa, 0x5e, 0x18, 0xbd, 0x83, 0xd3, 0x2c, 0x98, 0xba, 0xcc, 0x5f, 0x7d, 0x0e]);
        fs::write(old.join("exefs").join("main"), main).unwrap();
        let ro = scan_need(old.to_str().unwrap(), Some(builds.clone()));
        assert!(ro.chosen.is_none());
        assert_eq!(ro.errors.join(" "), "These game files are from an older version. Update the game on your Switch 2 to 3.0.0, then dump again.");
        let short = dump("short", 0xaa, 1);
        assert!(scan_need(short.to_str().unwrap(), Some(builds.clone())).chosen.is_none());
        let r = scan_need(other.to_str().unwrap(), Some(builds.clone()));
        assert!(r.chosen.is_none());
        assert_eq!(r.errors.join(" "), "These game files are a different version. This release needs 3.0.0.");
        // a dump without the update names the main version to update to
        let base = std::env::temp_dir().join(format!("pkp-builds-baseonly-{}", std::process::id()));
        let _ = fs::remove_dir_all(&base);
        fs::create_dir_all(&base).unwrap();
        fs::rename(&other, base.join("base")).unwrap();
        let r = scan_need(base.to_str().unwrap(), Some(builds.clone()));
        assert_eq!(r.errors.join(" "), "This dump holds the base game only. Update the game on your Switch 2 to 3.0.0, then dump again.");
        let _ = fs::remove_dir_all(&base);
        for d in [new, old, short] {
            let _ = fs::remove_dir_all(d);
        }
    }
}

mod add_on_tests {
    use super::*;

    fn add_on(dir: &Path) {
        fs::create_dir_all(dir.join("0400A3A01EE4D001").join("romfs")).unwrap();
    }

    #[test]
    fn add_ons_are_found_from_the_dump_or_a_folder_inside_it() {
        let dump = std::env::temp_dir().join(format!("pkp-aoc-near-{}", std::process::id()));
        let _ = fs::remove_dir_all(&dump);
        let update = dump.join("updates").join("655360");
        fs::create_dir_all(update.join("exefs")).unwrap();
        fs::create_dir_all(dump.join("base").join("romfs")).unwrap();
        fs::write(update.join("exefs").join("main"), b"").unwrap();
        fs::write(update.join("exefs").join("main.npdm"), b"").unwrap();
        // no add-ons anywhere
        assert!(add_ons_near(&dump).1.is_empty());
        // a folder that is not an add-on id, or has no romfs/, does not count
        fs::create_dir_all(dump.join("aoc").join("notanid").join("romfs")).unwrap();
        fs::create_dir_all(dump.join("aoc").join("0400A3A01EE4D002")).unwrap();
        assert!(add_ons_near(&dump).1.is_empty());
        add_on(&dump.join("aoc"));
        let want = (fwd(&dump.join("aoc")), vec!["0400A3A01EE4D001".to_string()]);
        for picked in [dump.clone(), update.clone(), update.join("exefs"), dump.join("base"), dump.join("base").join("romfs")] {
            assert_eq!(add_ons_near(&picked), want, "picked {}", picked.display());
        }
        assert_eq!(dump_root_of(&update.join("exefs")), Some(dump.clone()));
        assert_eq!(dump_root_of(&dump), None);
        let _ = fs::remove_dir_all(&dump);
    }
}

mod nso_tests {
    use super::*;

    #[test]
    fn a_program_file_that_lost_bytes_is_short_by_their_number() {
        // code compressed (0x20 of 0x80 bytes at 0x100), constants plain (0x40 at 0x120), no data
        let mut v = vec![0u8; 0x160];
        v[..4].copy_from_slice(b"NSO0");
        for (at, word) in [(0x0C, 1u32), (0x10, 0x100), (0x18, 0x80), (0x60, 0x20), (0x20, 0x120), (0x28, 0x40), (0x64, 0xFFFF)] {
            v[at..at + 4].copy_from_slice(&word.to_le_bytes());
        }
        let p = std::env::temp_dir().join(format!("pkp-nso-{}", std::process::id()));
        let short = |bytes: &[u8]| {
            fs::write(&p, bytes).unwrap();
            nso_short(&p)
        };
        assert_eq!(short(&v), Some(0));
        assert_eq!(short(&v[..0x150]), Some(0x10));
        assert_eq!(short(&v[..0x6F]), None);
        assert_eq!(short(&[v.as_slice(), &[0; 9]].concat()), Some(0));
        assert_eq!(short(&[b"MOD0", &v[4..]].concat()), None);
        v[0x30..0x34].fill(0xFF);
        v[0x38..0x3C].fill(0xFF);
        assert_eq!(short(&v), Some(2 * u64::from(u32::MAX) - 0x160), "sizes near 4 GB do not overflow");
        let _ = fs::remove_file(&p);
        assert_eq!(nso_short(&p), None);
    }
}
