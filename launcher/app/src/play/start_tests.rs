// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
//! A shell script stands in for the game. Set up's own answer is not asked here (build/ has that).

#![cfg(unix)]

use super::*;
use crate::fsutil::TestDir;
use std::os::unix::fs::PermissionsExt;

fn script(dir: &Path, body: &str) -> PathBuf {
    let path = dir.join("stand-in.sh");
    std::fs::write(&path, format!("#!/bin/sh\n{body}\n")).unwrap();
    std::fs::set_permissions(&path, std::fs::Permissions::from_mode(0o755)).unwrap();
    path
}

fn play(request: &Request, body: &str) -> Exit {
    let exe = script(&request.game_dir, body);
    let (sender, ended) = mpsc::channel();
    // a script that was just written may still be open in a test that is starting its own
    let game = (0..50)
        .find_map(|_| {
            let sender = sender.clone();
            launch(request, &exe, Turn::take().unwrap(), Box::new(move || sender.send(()).unwrap()))
                .map_err(|_| std::thread::sleep(Duration::from_millis(20)))
                .ok()
        })
        .unwrap();
    ended.recv().unwrap();
    game.exit().unwrap()
}

#[test]
fn the_game_gets_its_save_folder_and_its_end_is_told() {
    let dir = TestDir::new("start");
    std::fs::write(dir.join("pkp.ini"), "[net]\ncloud_server = 10.0.0.1\n").unwrap();
    let request = Request { game_dir: dir.to_path_buf(), cfg: Config::default(), profile: None };
    let exit = play(&request, "echo \"$@\" > args; echo \"[$NXRT_NET_CLOUD_SERVER] $RECOMPIA_SESSION_DIR\" > env");
    assert!(exit.well(), "{exit:?}");
    assert_eq!(std::fs::read_to_string(dir.join("args")).unwrap(), "--log pkp.log --ini pkp.ini\n");
    assert!(std::fs::read_to_string(dir.join("env")).unwrap().starts_with("[] "), "a server is not used unasked");
    assert_eq!(Ini::read(&dir.join("pkp.ini")).unwrap().get("fs", "save_dir").as_deref(), Some("save"));
    assert!(dir.join("save").is_dir() && !dir.join("profiles.json").exists());
    let exit = play(&request, "echo x > pkp_crash.txt; exit 3");
    assert_eq!((exit.code, exit.reports.len()), (Some(3), 1));
}

#[test]
fn copies_are_made_while_playing_when_wanted() {
    let dir = crate::players::testing::install("start-timed");
    crate::players::testing::put(&dir, "pkp.ini", "[backup]\ninterval_minutes = 1\n");
    let (stop, ended) = mpsc::channel();
    let game = dir.to_path_buf();
    let thread = std::thread::spawn(move || copy_while_playing(&game, &ended, Duration::from_millis(5), Duration::from_millis(30)));
    std::thread::sleep(Duration::from_millis(400));
    drop(stop);
    thread.join().unwrap();
    assert_eq!(backup::list(&dir).unwrap().len(), 1, "one: the save did not change");
}
