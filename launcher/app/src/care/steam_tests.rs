// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
//! Steam's file, on made-up ones only.

use super::*;
use crate::care::steam_vdf::write;
use std::cell::Cell;

const CLOSED: fn() -> bool = || false;

fn text(entry: &[(&str, &str)]) -> Entry {
    entry.iter().map(|(k, v)| (k.to_string(), Val::Str(v.to_string()))).collect()
}

/// A file with another program's entry, one of the player's own that starts PKPal, and fields we do not know.
fn theirs() -> Vec<u8> {
    let mut other = text(&[("appname", "Other"), ("exe", "\"/bin/other\""), ("Extra", "kept")]);
    other.push(("appid".into(), Val::Int(0x8123_4567)));
    let mine = text(&[("AppName", "PKPal quick"), ("Exe", "\"/games/PKPal\""), ("LaunchOptions", "--play")]);
    write(&[("shortcuts".into(), Val::Map(vec![("0".into(), Val::Map(other)), ("1".into(), Val::Map(mine))]))])
}

fn account(dir: &Path, number: &str, vdf: Option<&[u8]>) -> PathBuf {
    let config = dir.join("Steam/userdata").join(number).join("config");
    fs::create_dir_all(&config).unwrap();
    if let Some(bytes) = vdf {
        fs::write(config.join("shortcuts.vdf"), bytes).unwrap();
    }
    config
}

fn names(config: &Path) -> Vec<String> {
    let mut root = parse(&fs::read(config.join("shortcuts.vdf")).unwrap()).unwrap();
    shortcuts_mut(&mut root).iter().map(|(_, v)| match v {
        Val::Map(e) => get_str(e, "AppName").unwrap().to_string(),
        _ => panic!(),
    }).collect()
}

fn players(names: &[&str]) -> Vec<(String, String)> {
    names.iter().enumerate().map(|(i, n)| (format!("p{i}"), n.to_string())).collect()
}

#[test]
fn add_and_remove_leave_every_other_entry_as_it_was() {
    let dir = fsutil::TestDir::new("steam");
    let (first, second) = (account(&dir, "11", Some(&theirs())), account(&dir, "22", None));
    account(&dir, "0", None);
    let found = accounts(&[dir.join("Steam")]);
    assert_eq!(found.len(), 2);
    let program = Path::new("/games/PKPal");
    assert_eq!(status_of(&found, &quoted(program), false), Status::Absent);
    add_to(&found, program, &players(&["Ana", "Bo"]), Icon::Leaf, &CLOSED).unwrap();
    assert_eq!(names(&first), ["Other", "PKPal quick", "PKPal", "PKPal (Ana)", "PKPal (Bo)"]);
    assert_eq!(names(&second), ["PKPal", "PKPal (Ana)", "PKPal (Bo)"]);
    assert_eq!(status_of(&found, &quoted(program), false), Status::Present);
    assert_eq!(fs::read(first.join(BACKUP)).unwrap(), theirs());
    let once = fs::read(first.join("shortcuts.vdf")).unwrap();
    add_to(&found, program, &players(&["Ana", "Bo"]), Icon::Leaf, &CLOSED).unwrap();
    assert_eq!(fs::read(first.join("shortcuts.vdf")).unwrap(), once, "a second add changes nothing");
    add_to(&found, program, &players(&["Ana"]), Icon::Leaf, &CLOSED).unwrap();
    assert_eq!(names(&first), ["Other", "PKPal quick", "PKPal"]);
    assert_eq!(fs::read(first.join(BACKUP)).unwrap(), theirs(), "the copy stays the file as the player had it");
    remove_from(&found, program, &CLOSED).unwrap();
    assert_eq!(fs::read(first.join("shortcuts.vdf")).unwrap(), theirs());
    assert_eq!(fs::read_dir(first.join("grid")).unwrap().count(), 0);
}

#[test]
fn nothing_is_written_while_steam_runs() {
    let dir = fsutil::TestDir::new("steam-running");
    let config = account(&dir, "11", Some(&theirs()));
    let found = accounts(&[dir.join("Steam")]);
    let program = Path::new("/games/PKPal");
    assert_eq!(status_of(&found, &quoted(program), true), Status::Running);
    assert_eq!(add_to(&found, program, &[], Icon::Leaf, &|| true).unwrap_err().key, "care.steam.running");
    assert_eq!(remove_from(&found, program, &|| true).unwrap_err().key, "care.steam.running");
    // Steam started between the first look and the write
    let looks = Cell::new(0);
    let started = || looks.replace(looks.get() + 1) > 0;
    assert_eq!(add_to(&found, program, &[], Icon::Leaf, &started).unwrap_err().key, "care.steam.running");
    assert_eq!(fs::read(config.join("shortcuts.vdf")).unwrap(), theirs());
}

#[test]
fn a_file_we_cannot_read_whole_stops_everything_before_a_write() {
    let mut trailing = theirs();
    trailing.push(7);
    let mut latin = theirs();
    let at = latin.windows(5).position(|w| w == b"Other").unwrap();
    latin[at] = 0xff; // not UTF-8: reading it as text would change it
    for (i, bad) in [vec![9, 1, 2, 3], theirs()[..20].to_vec(), trailing, latin].iter().enumerate() {
        let dir = fsutil::TestDir::new(&format!("steam-bad{i}"));
        let (good, broken) = (account(&dir, "11", Some(&theirs())), account(&dir, "22", Some(bad)));
        let found = accounts(&[dir.join("Steam")]);
        let error = add_to(&found, Path::new("/games/PKPal"), &[], Icon::Leaf, &CLOSED).unwrap_err();
        assert_eq!(error.key, "care.steam.unreadable", "case {i}");
        assert_eq!(fs::read(broken.join("shortcuts.vdf")).unwrap(), *bad);
        assert_eq!(fs::read(good.join("shortcuts.vdf")).unwrap(), theirs());
        assert!(!good.join(BACKUP).exists() && !good.join("grid").exists());
    }
}

#[test]
fn a_failed_write_leaves_steams_file_whole() {
    let dir = fsutil::TestDir::new("steam-fail");
    let config = account(&dir, "11", Some(&theirs()));
    fs::create_dir(config.join(BACKUP)).unwrap(); // the copy cannot be made: a folder is in the way
    let found = accounts(&[dir.join("Steam")]);
    let error = add_to(&found, Path::new("/games/PKPal"), &[], Icon::Leaf, &CLOSED).unwrap_err();
    assert_eq!(error.key, "care.steam.failed");
    assert_eq!(fs::read(config.join("shortcuts.vdf")).unwrap(), theirs());
    assert_eq!(fs::read_dir(&config).unwrap().count(), 2, "no half file beside it");
}

#[test]
fn another_icon_reaches_our_entries_only_and_leaves_steams_file() {
    let dir = fsutil::TestDir::new("steam-icon");
    let config = account(&dir, "11", Some(&theirs()));
    let found = accounts(&[dir.join("Steam")]);
    let program = Path::new("/games/PKPal");
    let picture = |name: &str| icon_file(&config.join("grid"), short_id(&quoted(program), name));
    change_icon_in(&found, program, Icon::Flower).unwrap();
    assert!(!config.join("grid").exists(), "PKPal was never added: nothing to change");
    add_to(&found, program, &players(&["Ana", "Bo"]), Icon::Leaf, &CLOSED).unwrap();
    let before = fs::read(config.join("shortcuts.vdf")).unwrap();
    fs::write(picture("PKPal (Bo)"), "the player's own").unwrap();
    change_icon_in(&found, program, Icon::Flower).unwrap();
    for name in ["PKPal", "PKPal (Ana)"] {
        assert!(fs::read(picture(name)).unwrap() == png(Icon::Flower), "{name}");
    }
    assert_eq!(fs::read(picture("PKPal (Bo)")).unwrap(), b"the player's own");
    assert_eq!(fs::read(config.join("shortcuts.vdf")).unwrap(), before);
    remove_from(&found, program, &CLOSED).unwrap();
    assert_eq!(fs::read_dir(config.join("grid")).unwrap().count(), 1, "only the player's own is left");
}
