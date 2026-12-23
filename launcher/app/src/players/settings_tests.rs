// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors

use super::*;
use crate::players::testing::{self, all, install, put};
use std::fs;

const VSYNC: Key = Key(File::Controls, "display", "vsync");
const YAW: Key = Key(File::Controls, "mouse", "yaw");
const AIM: Key = Key(File::Game, "pkp", "camera_aim");
const WIDTH: Key = Key(File::Game, "video", "width");

#[test]
fn a_key_goes_to_the_file_the_game_reads_it_from() {
    let d = install("settings-route");
    crate::players::list::add(&d, "Misty").unwrap();
    let own = |name: &str| all(&d).into_iter().filter(|(n, _)| n.starts_with("profiles/p") && n.ends_with(name)).map(|e| e.1).next().unwrap();
    set(&d, &[(AIM, Some("1")), (WIDTH, Some("1280")), (VSYNC, Some("0")), (YAW, Some("0.9"))]).unwrap();
    assert!(String::from_utf8(own("player.ini")).unwrap().contains("camera_aim = 1"));
    assert!(String::from_utf8(own("controls.ini")).unwrap().contains("yaw = 0.9"));
    let shared = fs::read_to_string(d.join("pkp.ini")).unwrap();
    assert!(shared.contains("camera_aim = 0") && shared.contains("width = 1280"));
    assert_eq!(get(&d, AIM).unwrap().as_deref(), Some("1"));
    assert_eq!(get(&d, YAW).unwrap().as_deref(), Some("0.9"));
    assert_eq!(get(&d, VSYNC).unwrap().as_deref(), Some("0"));
    set(&d, &[(AIM, None)]).unwrap();
    assert_eq!(get(&d, AIM).unwrap(), None);
}

#[test]
fn all_values_or_none() {
    let d = install("settings-all");
    let before = all(&d);
    testing::running(true);
    assert_eq!(set(&d, &[(WIDTH, Some("1"))]).unwrap_err().key, "players.game_running");
    testing::running(false);
    fs::remove_file(d.join("controls.ini")).unwrap();
    assert_eq!(set(&d, &[(WIDTH, Some("1")), (VSYNC, Some("0"))]).unwrap_err().key, "players.no_controls");
    fs::write(d.join("controls.ini"), &before["controls.ini"]).unwrap();
    fs::write(d.join("controls.ini"), b"[a]\nb = \xff\n").unwrap();
    assert!(set(&d, &[(WIDTH, Some("1")), (VSYNC, Some("0"))]).is_err());
    assert_eq!(fs::read(d.join("pkp.ini")).unwrap(), before["pkp.ini"]);
}

#[test]
fn a_write_that_fails_takes_back_the_one_before() {
    let d = install("settings-back");
    let before = fs::read(d.join("pkp.ini")).unwrap();
    // the second file cannot be made: a file lies where its folder should
    put(&d, "pkp.ini", "[play]\nplayer_controls = blocked/controls.ini\n");
    put(&d, "blocked", "");
    let pkp = fs::read(d.join("pkp.ini")).unwrap();
    assert!(set(&d, &[(WIDTH, Some("1")), (YAW, Some("2"))]).is_err());
    assert_eq!(fs::read(d.join("pkp.ini")).unwrap(), pkp);
    assert_ne!(pkp, before);
}
