// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors

use super::*;
use crate::players::testing::{self, all, install, put, save, KEY, KEY_B, UID_B};
use crate::players::{account, backup};
use std::fs;

const NET: &str = "aaaabbbbccccddddeeeeffff00001111";

/// Two profiles as an earlier build left them, the second active.
fn existing(name: &str) -> crate::fsutil::TestDir {
    let d = install(name);
    put(&d, "pkp.ini", &format!("; mine\r\n[fs]\r\nexefs = nup_dump/exefs\r\nsave_dir = save\r\n\r\n[account]\r\nuid = {UID_B}\r\nnickname = Misty\r\n\r\n[net]\r\nuid = {NET}\r\n\r\n[play]\r\nplayer_controls = profiles/p00112233/controls.ini\r\nplayer_ini = profiles/p00112233/player.ini\r\n"));
    put(&d, "profiles.json", r#"{"version":2,"active":"p00112233","order":["default","p00112233"],"profiles":[],"extra":1}"#);
    put(&d, "profiles/default/profile.json", r#"{"id":"default","name":"Ash","uid":"","nickname":"Ash","net_uid":"11112222333344445555666677778888","launcher":{"theme":"a/b"},"later":true}"#);
    put(&d, "profiles/p00112233/profile.json", &format!(r#"{{"id":"p00112233","name":"Misty","uid":"{UID_B}","nickname":"Misty","net_uid":"{NET}"}}"#));
    for id in ["default", "p00112233"] {
        put(&d, &format!("profiles/{id}/player.ini"), "[pkp]\ncamera_aim = 1\n");
        put(&d, &format!("profiles/{id}/controls.ini"), "[mouse]\nyaw = 0.5\n");
    }
    save(&d, KEY_B, "second");
    d
}

#[test]
fn an_existing_install_is_read_and_started_without_a_byte_changing() {
    let d = existing("list-existing");
    let before = all(&d);
    let players = load(&d).unwrap();
    assert_eq!(players.profiles.iter().map(|p| p.name.as_str()).collect::<Vec<_>>(), ["Ash", "Misty"]);
    assert_eq!(players.active().name, "Misty");
    assert_eq!(account::locate(&d), (d.join("save"), KEY_B.to_string()));
    assert!(backup::list(&d).unwrap().is_empty());
    apply_active(&d).unwrap();
    assert_eq!(all(&d), before);
}

#[test]
fn switching_and_back_keeps_saves_unknown_fields_and_comments() {
    let d = existing("list-switch");
    let saves = all(&d.join("save"));
    select(&d, "ash").unwrap();
    assert_eq!(account::locate(&d).1, KEY);
    let ini = fs::read_to_string(d.join("pkp.ini")).unwrap();
    assert!(ini.starts_with("; mine\r\n") && ini.contains("uid = \r\n") && ini.contains("profiles/default/player.ini"), "{ini}");
    select(&d, "p00112233").unwrap();
    assert_eq!(account::locate(&d).1, KEY_B);
    assert_eq!(all(&d.join("save")), saves);
    let record = fs::read_to_string(d.join("profiles/default/profile.json")).unwrap();
    assert!(record.contains("\"theme\"") && record.contains("\"later\""));
    assert!(fs::read_to_string(d.join("profiles.json")).unwrap().contains("\"extra\""));
}

#[test]
fn add_rename_remove() {
    let d = install("list-add");
    put(&d, "save/coop-uid.txt", NET);
    let saves = all(&d.join("save"));
    let players = add(&d, " Misty ").unwrap();
    let id = players.active.clone();
    assert_eq!(players.active().name, "Misty");
    assert_eq!(players.profiles[0].net_uid, NET, "the first profile keeps its Link Play identity");
    assert_ne!(account::locate(&d).1, KEY);
    assert_eq!(add(&d, "misty").unwrap_err().key, "players.name_taken");
    assert_eq!(add(&d, "  ").unwrap_err().key, "players.name_empty");
    assert_eq!(add(&d, &"x".repeat(25)).unwrap_err().key, "players.name_long");
    assert_eq!(rename(&d, &id, "Brock").unwrap().active().nickname, "Brock");
    assert_eq!(remove(&d, "default").unwrap_err().key, "players.first");
    assert_eq!(remove(&d, &id).unwrap().active, "default");
    assert_eq!(account::locate(&d).1, KEY);
    assert!(d.join("profiles").join(&id).is_dir());
    assert_eq!(all(&d.join("save")), saves);
}

#[test]
fn nothing_is_written_without_profiles_or_while_the_game_runs() {
    let d = install("list-nothing");
    let before = all(&d);
    assert_eq!(load(&d).unwrap().profiles.len(), 1);
    select(&d, "player").unwrap();
    apply_active(&d).unwrap();
    assert_eq!(select(&d, "Amy").unwrap_err().key, "players.unknown");
    testing::running(true);
    for result in [add(&d, "Amy"), select(&d, "player"), remove(&d, "p1")] {
        assert_eq!(result.unwrap_err().key, "players.game_running");
    }
    testing::running(false);
    assert_eq!(all(&d), before);
}

#[test]
fn a_version_1_list_moves_over_and_a_damaged_one_is_copied_aside() {
    let d = install("list-v1");
    put(&d, "profiles.json", &format!(r#"{{"active":"default","profiles":[{{"id":"default","name":"A","uid":"","nickname":"A","net_uid":""}},{{"id":"../evil","name":"B","uid":"{UID_B}","nickname":"B","net_uid":""}}]}}"#));
    let players = load(&d).unwrap();
    assert!(players.profiles.iter().all(|p| is_id(&p.id) && p.net_uid.len() == 32));
    assert_eq!(load(&d).unwrap(), players);
    put(&d, "profiles.json", "broken");
    assert_eq!(load(&d).unwrap(), players, "the records are the truth");
    assert_eq!(fs::read_to_string(d.join("profiles.json")).unwrap(), "broken");
    add(&d, "Sam").unwrap();
    assert!(all(&d).iter().any(|(n, v)| n.starts_with("profiles.json.damaged-") && v == b"broken"));
}
