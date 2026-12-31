// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors

use super::*;
use crate::jobs::{Job, Outcome, State};
use crate::players::export::export;
use crate::players::testing::{self, all, install, put, save, KEY, KEY_B};
use std::sync::Arc;

/// Runs `work` as a job would.
fn with_job(work: impl FnOnce(&Job) -> Result<String>) -> Outcome {
    Job::here("tab.saves", Arc::new(|_: &State| ()), |_| (), work)
}

fn run_import(game: &Path, source: &Path) -> Outcome {
    with_job(|job| import(job, game, source))
}

fn live(d: &Path, part: &str) -> String {
    fs::read_to_string(d.join(format!("save/account/{KEY}/{part}/{part}.BIN"))).unwrap()
}

#[test]
fn an_import_keeps_the_old_save_twice_and_leaves_the_source_alone() {
    let d = install("import");
    let other = crate::fsutil::TestDir::new("import-source");
    for part in PARTS {
        put(&other, &format!("save/{part}/{part}.BIN"), "brought");
    }
    let before = all(&other);
    assert!(matches!(run_import(&d, &other), Outcome::Done(_)));
    assert_eq!(live(&d, "G00"), "brought");
    assert_eq!(all(&other), before);
    let kept = all(&d);
    let old = |start: &str| kept.iter().any(|(n, v)| n.starts_with(start) && n.ends_with("G00.BIN") && v == b"first G00");
    assert!(old("save.before-") && old("save-backups/"));
}

#[test]
fn an_export_comes_back_through_import_and_never_replaces_a_file() {
    let d = install("export");
    let out = crate::fsutil::TestDir::new("export-out");
    let zips = [(); 2].map(|()| {
        let mut zip = PathBuf::new();
        with_job(|job| {
            zip = export(job, &d, &out)?;
            Ok(String::new())
        });
        zip
    });
    assert_ne!(zips[0], zips[1]);
    let names: Vec<_> = crate::players::zip::read(&fs::read(&zips[0]).unwrap()).unwrap().into_iter().map(|f| f.0).collect();
    assert!(names.contains(&format!("save/account/{KEY}.meta")) && names.contains(&format!("save/account/{KEY}/S00/S00.BIN")), "{names:?}");
    put(&d, &format!("save/account/{KEY}/G00/G00.BIN"), "changed");
    assert!(matches!(run_import(&d, &zips[0]), Outcome::Done(_)));
    assert_eq!(live(&d, "G00"), "first G00");
    assert!(!fs::read_dir(&*d).unwrap().flatten().any(|e| e.file_name().to_string_lossy().starts_with("save-import")));
}

#[test]
fn every_refused_import_leaves_the_save_as_it_was() {
    let d = install("import-fail");
    let other = crate::fsutil::TestDir::new("import-fail-source");
    let before = all(&d.join("save"));
    let check = |source: &Path, key: &str| {
        match run_import(&d, source) {
            Outcome::Failed(e) => assert_eq!(e.key, key),
            o => panic!("{o:?}"),
        }
        assert_eq!(all(&d.join("save")), before, "{key}");
    };
    check(&other, "players.import_none");
    fs::create_dir_all(other.join("G00")).unwrap();
    fs::create_dir_all(other.join("S00")).unwrap();
    check(&other, "players.import_none");
    put(&other, "bad.zip", "not a zip");
    check(&other.join("bad.zip"), "players.zip_bad");
    check(&d.join("save"), "players.import_inside");
    put(&other, "G00/G00.BIN", "x");
    testing::running(true);
    check(&other, "players.game_running");
    testing::running(false);
    save(&other, "a", "one");
    save(&other, "b", "two");
    fs::remove_dir_all(other.join("G00")).unwrap();
    check(&other.join("save"), "players.import_many");
}

#[test]
fn an_import_into_an_empty_install_writes_the_meta_the_game_needs() {
    let d = crate::fsutil::TestDir::new("import-empty");
    let other = crate::fsutil::TestDir::new("import-empty-source");
    save(&other, KEY_B, "theirs");
    put(&other, &format!("save/account/{KEY_B}/E00/E00.BIN"), "theirs E00");
    assert!(matches!(run_import(&d, &other), Outcome::Done(_)));
    assert_eq!(live(&d, "G00"), "theirs G00");
    assert_eq!(live(&d, "E00"), "theirs E00");
    assert_eq!(fs::read_to_string(d.join(format!("save/account/{KEY}.meta"))).unwrap(), testing::meta(KEY));
}

#[test]
fn a_folder_or_zip_that_holds_a_players_folder_is_enough() {
    let d = install("import-wrapped");
    let other = crate::fsutil::TestDir::new("import-wrapped-source");
    save(&other, KEY_B, "theirs");
    // what a right click on the player's folder makes: the folder itself is the zip's only entry
    assert!(matches!(run_import(&d, &other.join("save/account")), Outcome::Done(_)));
    assert_eq!(live(&d, "G00"), "theirs G00");
}

#[test]
fn saves_of_this_game_are_found_and_others_are_not() {
    let d = crate::fsutil::TestDir::new("sources");
    let own = ["G00/CMNDAT.BIN", "S00/SYDAT.BIN"];
    for at in ["nand/user/save/0000000000000000/A/0400A3A01EE4C000", "nand/user/save/0000000000000000/C/0100000000001234", "bis/user/save/5/1", "bis/user/save/5/2"] {
        own.iter().for_each(|f| put(&d, &format!("{at}/{f}"), "x"));
    }
    let found = found_in(Some(d.to_path_buf()), Some(d.to_path_buf()));
    let mut got: Vec<_> = found.iter().map(|f| (f.program.as_str(), f.path.strip_prefix(&*d).unwrap().to_path_buf())).collect();
    got.sort();
    assert_eq!(got, [("Eden", "nand/user/save/0000000000000000/A/0400A3A01EE4C000".into()), ("Ryujinx", "bis/user/save/5/1".into())]);
}

/// A folder from a read-only drive: the game must be able to write its save afterwards.
#[test]
fn a_read_only_source_gives_a_save_that_can_be_written() {
    let d = install("import-read-only");
    let other = crate::fsutil::TestDir::new("import-read-only-source");
    for part in PARTS {
        put(&other, &format!("{part}/{part}.BIN"), "brought");
        let file = other.join(format!("{part}/{part}.BIN"));
        let mut mode = fs::metadata(&file).unwrap().permissions();
        mode.set_readonly(true);
        fs::set_permissions(&file, mode).unwrap();
    }
    assert!(matches!(run_import(&d, &other), Outcome::Done(_)));
    let live = d.join(format!("save/account/{KEY}/G00/G00.BIN"));
    assert!(!fs::metadata(live).unwrap().permissions().readonly());
}

#[test]
fn a_save_whose_game_was_cut_off_is_not_brought_in() {
    let d = install("import-unfinished");
    let other = install("import-unfinished-source");
    put(&other, &format!("save/account/{KEY}.commit"), "marker");
    let before = all(&d);
    assert!(matches!(run_import(&d, &other), Outcome::Failed(e) if e.key == "players.save_unfinished"));
    assert_eq!(all(&d), before);
}
