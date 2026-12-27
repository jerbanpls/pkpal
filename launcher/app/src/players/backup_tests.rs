// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors

use super::*;
use crate::players::testing::{self, all, install, put, KEY};

fn part(d: &Path) -> PathBuf {
    d.join("save/account").join(KEY).join("G00/G00.BIN")
}

#[test]
fn a_copy_is_in_the_format_of_the_earlier_builds_and_an_unchanged_save_is_not_copied_again() {
    let d = install("backup-format");
    let copy = make(&d, Kind::ByHand).unwrap().unwrap();
    assert_eq!((copy.kind, copy.player.as_str()), (Kind::ByHand, "Player"));
    assert!(copy.name.ends_with("-manual") && copy.at > 1_700_000_000);
    let folder = d.join("save-backups").join(KEY).join(&copy.name);
    assert!(folder.join("data/G00/G00.BIN").is_file() && folder.join("meta").is_file());
    let text = fs::read_to_string(folder.join("manifest.json")).unwrap();
    for field in ["\"version\": 1", "\"created\"", "\"kind\": \"manual\"", "\"key\"", "\"files\": 3", "\"hash\""] {
        assert!(text.contains(field), "{field}: {text}");
    }
    assert_eq!(list(&d).unwrap(), [copy]);
    assert_eq!(make(&d, Kind::ByHand).unwrap(), None);
    assert!(make(&d, Kind::Before).unwrap().is_some(), "a copy before a change is always made");
}

#[test]
fn restore_copies_the_present_save_first_and_can_be_undone() {
    let d = install("backup-restore");
    let old = make(&d, Kind::ByHand).unwrap().unwrap();
    put(&d, &format!("save/account/{KEY}/G00/G00.BIN"), "after the bug");
    put(&d, &format!("save/account/{KEY}.commit"), "marker");
    restore(&d, &old.name).unwrap();
    assert_eq!(fs::read_to_string(part(&d)).unwrap(), "first G00");
    assert!(!d.join(format!("save/account/{KEY}.commit")).exists());
    assert!(all(&d).iter().any(|(n, v)| n.contains(".replaced-") && n.ends_with(".commit") && v == b"marker"), "unfinished files are kept");
    let before = list(&d).unwrap().into_iter().find(|c| c.kind == Kind::Before).unwrap();
    restore(&d, &before.name).unwrap();
    assert_eq!(fs::read_to_string(part(&d)).unwrap(), "after the bug");
}

#[test]
fn the_oldest_copy_before_a_change_can_still_be_restored() {
    let d = install("backup-oldest");
    for i in 0..KEEP_BEFORE {
        put(&d, &format!("save/account/{KEY}/G00/G00.BIN"), &format!("state {i}"));
        make(&d, Kind::Before).unwrap();
    }
    let oldest = list(&d).unwrap().pop().unwrap();
    restore(&d, &oldest.name).unwrap();
    assert_eq!(fs::read_to_string(part(&d)).unwrap(), "state 0");
}

#[test]
fn every_refused_or_failed_restore_leaves_the_save_as_it_was() {
    let d = install("backup-fail");
    let copy = make(&d, Kind::ByHand).unwrap().unwrap();
    put(&d, &format!("save/account/{KEY}/G00/G00.BIN"), "now");
    let live = || all(&d.join("save"));
    let before = live();
    let check = |name: &str| {
        assert!(restore(&d, name).is_err(), "{name}");
        assert_eq!(live(), before, "{name}");
    };
    for bad in ["", "..", "../x", "a/b", "nothing"] {
        check(bad);
    }
    testing::running(true);
    check(&copy.name);
    testing::running(false);
    let folder = d.join("save-backups").join(KEY).join(&copy.name);
    put(&folder, "data/G00/G00.BIN", "damaged");
    check(&copy.name);
    fs::remove_dir_all(folder.join("data")).unwrap();
    check(&copy.name);
}

#[cfg(unix)]
#[test]
fn a_copy_that_fails_stops_the_restore() {
    let d = install("backup-nocopy");
    let copy = make(&d, Kind::ByHand).unwrap().unwrap();
    put(&d, &format!("save/account/{KEY}/G00/G00.BIN"), "now");
    // a file that cannot be read makes the copy of the present save fail
    std::os::unix::fs::symlink("nowhere", d.join("save/account").join(KEY).join("broken")).unwrap();
    assert!(restore(&d, &copy.name).is_err());
    assert_eq!(fs::read_to_string(part(&d)).unwrap(), "now");
    assert!(!fs::read_dir(d.join("save/account")).unwrap().flatten().any(|e| e.file_name().to_string_lossy().contains(".restore-")));
}

#[test]
fn only_so_many_copies_stay_and_unknown_kinds_are_left_alone() {
    let d = install("backup-prune");
    put(&d, "pkp.ini", "[backup]\nkeep = 2\n");
    for i in 0..4 {
        put(&d, &format!("save/account/{KEY}/G00/G00.BIN"), &format!("state {i}"));
        make(&d, Kind::Timed).unwrap();
        make(&d, Kind::Before).unwrap();
    }
    let kinds = |k| list(&d).unwrap().iter().filter(|c| c.kind == k).count();
    assert_eq!((kinds(Kind::Timed), kinds(Kind::Before)), (2, KEEP_BEFORE));
}

#[test]
fn a_copy_made_by_hand_outlives_the_automatic_ones() {
    let d = install("backup-by-hand");
    put(&d, "pkp.ini", "[backup]\nkeep = 2\n");
    make(&d, Kind::Timed).unwrap();
    let mine = make(&d, Kind::ByHand).unwrap().expect("the automatic copy of the same save does not count");
    for i in 0..5 {
        put(&d, &format!("save/account/{KEY}/G00/G00.BIN"), &format!("state {i}"));
        make(&d, if i % 2 == 0 { Kind::Timed } else { Kind::AfterPlay }).unwrap();
    }
    let left = list(&d).unwrap();
    assert!(left.contains(&mine));
    assert_eq!(left.len(), 3);
}

#[test]
fn a_commit_under_way_stops_the_copy_only_while_the_game_runs() {
    let d = install("backup-commit");
    put(&d, &format!("save/account/{KEY}.journal.1"), "x");
    testing::running(true);
    assert_eq!(make(&d, Kind::Timed).unwrap_err().key, "players.backup_busy");
    testing::running(false);
    assert!(list(&d).unwrap().is_empty());
    assert!(make(&d, Kind::ByHand).unwrap().is_some());
}

#[test]
fn the_plan_reads_old_files_and_turns_nothing_on_by_itself() {
    let d = install("backup-plan");
    assert_eq!(plan(&d).unwrap(), Plan { every: 0, after_play: false, keep: 10 });
    put(&d, "pkp.ini", "[backup]\ninterval_minutes = 5\nkeep = 999\n");
    assert_eq!(plan(&d).unwrap(), Plan { every: 5, after_play: true, keep: 50 });
    let chosen = Plan { every: 0, after_play: true, keep: 3 };
    set_plan(&d, chosen).unwrap();
    assert_eq!(plan(&d).unwrap(), chosen);
}

#[test]
fn a_save_the_game_has_not_finished_is_in_no_copy_and_no_export() {
    let d = install("backup-half");
    let marker = format!("save/account/{KEY}.commit");
    put(&d, &marker, "x");
    for kind in [Kind::ByHand, Kind::AfterPlay] {
        assert_eq!(make(&d, kind).unwrap_err().key, "players.save_unfinished");
    }
    assert!(make(&d, Kind::Before).unwrap().is_some(), "a restore still works");
    fs::remove_file(d.join(marker)).unwrap();
    assert!(make(&d, Kind::ByHand).is_ok());
}

#[test]
fn trying_one_copy_after_the_other_keeps_the_newest_progress() {
    let d = install("backup-try");
    let mut old = Vec::new();
    for i in 0..5 {
        put(&d, &format!("save/account/{KEY}/G00/G00.BIN"), &format!("day {i}"));
        old.push(make(&d, Kind::ByHand).unwrap().unwrap());
    }
    put(&d, &format!("save/account/{KEY}/G00/G00.BIN"), "newest");
    old.iter().for_each(|c| restore(&d, &c.name).unwrap());
    let texts: Vec<String> = all(&d.join("save-backups")).values().map(|v| String::from_utf8_lossy(v).into_owned()).collect();
    assert!(texts.iter().any(|t| t == "newest"));
}
