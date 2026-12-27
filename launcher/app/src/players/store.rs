// SPDX-License-Identifier: GPL-3.0-or-later
// From Recompia's launcher (profile_store.rs, GPL-3.0-or-later), reshaped by PKPal.
//! Where the profiles live on disk:
//!
//!   <game>/profiles.json                 { version: 2, active, order: [ids], profiles: [...] }
//!   <game>/profiles/<id>/profile.json    { id, name, uid, nickname, net_uid, launcher: {...} }
//!   <game>/profiles/<id>/controls.ini    the player's controls; player.ini the player's keys of pkp.ini
//!
//! profiles.json keeps version 1's list beside the order, for an older launcher. The records are the truth. Fields this launcher
//! does not know are kept. A version 1 file is moved over at the first load; records first, then profiles.json in one rename.
//! When profiles.json does not read, the list comes from the records that are there.

use super::account::BUILT_IN_UID;
use super::list::{Players, Profile};
use crate::{fsutil, log, paths, Error, Explain, Result};
use serde::{Deserialize, Serialize};
use serde_json::{Map, Value};
use std::fs;
use std::path::{Path, PathBuf};

const FILE: &str = "profiles.json";
const DIR: &str = "profiles";
const RECORD: &str = "profile.json";
pub(super) const CONTROLS: &str = "controls.ini";
pub(super) const PLAYER_INI: &str = "player.ini";
pub(super) const DEFAULT_ID: &str = "default";
pub(super) const MAX_NAME: usize = 24;
/// The runtime's own default nickname.
const DEFAULT_NICKNAME: &str = "Player";
/// The runtime's Link Play uid of an install without profiles, in the save folder.
const COOP_UID_FILE: &str = "coop-uid.txt";
const VERSION: u64 = 2;

#[derive(Serialize, Deserialize, Clone, PartialEq)]
struct Record {
    #[serde(flatten)]
    profile: Profile,
    /// `launcher` and whatever else another launcher wrote
    #[serde(flatten)]
    rest: Map<String, Value>,
}

enum Found {
    Missing,
    Damaged,
    V1(Players),
    V2(String, Vec<Record>, Vec<String>, Map<String, Value>),
}

pub(super) fn exists(game_dir: &Path) -> bool {
    game_dir.join(FILE).is_file()
}

/// `file` of profile `id` relative to the game folder, as pkp.ini names it.
pub(super) fn rel(id: &str, file: &str) -> String {
    format!("{DIR}/{id}/{file}")
}

/// An id that can be a folder name on every system.
pub(super) fn safe_id(id: &str) -> bool {
    !id.is_empty() && id.len() <= 64 && id.bytes().all(|b| b.is_ascii_alphanumeric() || b == b'-' || b == b'_')
}

fn record_path(game_dir: &Path, id: &str) -> PathBuf {
    game_dir.join(rel(id, RECORD))
}

fn read_record(game_dir: &Path, id: &str) -> Option<Record> {
    if !safe_id(id) {
        return None;
    }
    let mut record: Record = serde_json::from_slice(&fs::read(record_path(game_dir, id)).ok()?).ok()?;
    record.profile.id = id.to_string(); // the folder is the id
    Some(record)
}

fn find(game_dir: &Path) -> Found {
    if !exists(game_dir) {
        return Found::Missing;
    }
    let value = fs::read(game_dir.join(FILE)).ok().and_then(|b| serde_json::from_slice::<Value>(&b).ok());
    let Some(Value::Object(mut map)) = value else { return Found::Damaged };
    if !map.contains_key("version") {
        return match serde_json::from_value::<Players>(Value::Object(map)) {
            Ok(p) if !p.profiles.is_empty() => Found::V1(p),
            _ => Found::Damaged,
        };
    }
    let version = map.remove("version").and_then(|v| v.as_u64());
    let active = map.remove("active").and_then(|v| v.as_str().map(String::from));
    let order = map.remove("order").and_then(|v| serde_json::from_value::<Vec<String>>(v).ok());
    map.remove("profiles");
    let (Some(VERSION), Some(active), Some(order)) = (version, active, order) else { return Found::Damaged };
    let records: Vec<Record> = order.iter().filter_map(|id| read_record(game_dir, id)).collect();
    if records.is_empty() {
        return Found::Damaged;
    }
    Found::V2(active, records, order, map)
}

/// The profile that stands for what pkp.ini holds now: the existing save.
fn default_players(game_dir: &Path) -> Players {
    let ini = super::read_ini(&game_dir.join(paths::PKP_INI));
    let get = |s: &str, k: &str| ini.get(s, k).unwrap_or_default().trim().to_string();
    let nickname = Some(get("account", "nickname")).filter(|n| !n.is_empty()).unwrap_or_else(|| DEFAULT_NICKNAME.into());
    let profile = Profile {
        id: DEFAULT_ID.into(),
        name: nickname.chars().take(MAX_NAME).collect(),
        uid: get("account", "uid"),
        nickname,
        net_uid: get("net", "uid"),
    };
    Players { active: DEFAULT_ID.into(), profiles: vec![profile] }
}

/// The stored profiles, or the one default profile (nothing is written then, nor for a damaged file).
pub(super) fn load(game_dir: &Path) -> Players {
    match find(game_dir) {
        Found::V2(active, records, ..) => Players { active, profiles: records.into_iter().map(|r| r.profile).collect() },
        Found::V1(mut players) => {
            if let Err(e) = migrate(game_dir, &mut players) {
                log::line("players", &format!("profiles.json stays as it was: {}", e.log_line()));
            }
            players
        }
        Found::Damaged => from_records(game_dir).unwrap_or_else(|| default_players(game_dir)),
        Found::Missing => default_players(game_dir),
    }
}

/// The players of a damaged profiles.json, by the records in `profiles/` (a removed player has one too and is listed again); the active one is the one whose save pkp.ini names. None: no
/// record belongs to that save, so who is active cannot be told.
fn from_records(game_dir: &Path) -> Option<Players> {
    let mut ids: Vec<String> = fs::read_dir(game_dir.join(DIR)).ok()?.flatten().filter_map(|e| e.file_name().into_string().ok()).collect();
    ids.sort_by_key(|id| (id != DEFAULT_ID, id.clone()));
    let profiles: Vec<Profile> = ids.iter().filter_map(|id| read_record(game_dir, id)).map(|r| r.profile).collect();
    let uid = &default_players(game_dir).profiles[0].uid;
    let active = profiles.iter().find(|p| p.uid.eq_ignore_ascii_case(uid))?.id.clone();
    log::line("players", &format!("{FILE} does not read: {} players taken from their records", profiles.len()));
    Some(Players { active, profiles })
}

fn migrate(game_dir: &Path, players: &mut Players) -> Result<()> {
    for i in 0..players.profiles.len() {
        let id = players.profiles[i].id.clone();
        if !safe_id(&id) || players.profiles[..i].iter().any(|p| p.id == id) {
            let new = format!("p{}", &new_uid(&taken(players))?[..8]);
            if players.active == id {
                players.active = new.clone();
            }
            players.profiles[i].id = new;
        }
    }
    save(game_dir, players)
}

pub(super) fn taken(players: &Players) -> Vec<String> {
    players.profiles.iter().flat_map(|p| [p.uid.clone(), p.net_uid.clone()]).collect()
}

/// A new account or Link Play uid, none of `taken`.
pub(super) fn new_uid(taken: &[String]) -> Result<String> {
    loop {
        let mut bytes = [0u8; 16];
        pokopia_relay::random::os_random(&mut bytes).or_error("error.internal")?;
        let uid: String = bytes.iter().map(|b| format!("{b:02x}")).collect();
        // a zero half is no account uid for the game, and the built-in user belongs to the default
        let zero = |half: &str| half.bytes().all(|b| b == b'0');
        if !zero(&uid[..16]) && !zero(&uid[16..]) && uid != BUILT_IN_UID && !taken.iter().any(|t| t.eq_ignore_ascii_case(&uid)) {
            return Ok(uid);
        }
    }
}

/// The install's own Link Play uid, which the runtime used so far, else a new one.
fn own_net_uid(game_dir: &Path, taken: &[String]) -> Result<String> {
    let own = fs::read_to_string(paths::save_dir(game_dir).join(COOP_UID_FILE)).unwrap_or_default();
    let own = own.trim_end_matches(['\r', '\n', ' ']);
    let valid = own.len() == 32 && own.bytes().all(|b| b.is_ascii_hexdigit()) && own.bytes().any(|b| b != b'0');
    if valid && !taken.iter().any(|t| t.eq_ignore_ascii_case(own)) {
        Ok(own.to_string())
    } else {
        new_uid(taken)
    }
}

fn write_json(path: &Path, value: &impl Serialize) -> Result<()> {
    let text = serde_json::to_string_pretty(value).or_error("error.internal")?;
    fsutil::write_atomic(path, text.as_bytes()).or_error("error.save_settings").map_err(|e| e.with("file", path.display()))
}

/// A damaged profiles.json is copied aside before it is replaced: it ties each name to its save.
fn keep_damaged(game_dir: &Path) -> Result<()> {
    if !matches!(find(game_dir), Found::Damaged) {
        return Ok(());
    }
    let stamp = fsutil::file_stamp();
    let target = (1..1000)
        .map(|i| game_dir.join(if i == 1 { format!("{FILE}.damaged-{stamp}") } else { format!("{FILE}.damaged-{stamp}-{i}") }))
        .find(|p| !p.exists())
        .ok_or_else(|| Error::new("players.files"))?;
    fs::copy(game_dir.join(FILE), target).or_error("players.files")?;
    Ok(())
}

/// Writes each profile's record (when it changes), then profiles.json. A profile whose record does not read keeps its place.
pub(super) fn save(game_dir: &Path, players: &mut Players) -> Result<()> {
    keep_damaged(game_dir)?;
    let (mut order, mut extra) = (Vec::new(), Map::new());
    if let Found::V2(_, _, old, rest) = find(game_dir) {
        order = old.into_iter().filter(|id| read_record(game_dir, id).is_none()).collect();
        extra = rest;
    }
    for i in 0..players.profiles.len() {
        if players.profiles[i].net_uid.trim().is_empty() {
            players.profiles[i].net_uid = own_net_uid(game_dir, &taken(players))?;
        }
        let profile = &players.profiles[i];
        if !safe_id(&profile.id) {
            return Err(Error::new("players.files").detail(format!("id {:?}", profile.id)));
        }
        let old = read_record(game_dir, &profile.id);
        let record = Record { profile: profile.clone(), rest: old.as_ref().map(|r| r.rest.clone()).unwrap_or_default() };
        if old.as_ref() != Some(&record) {
            write_json(&record_path(game_dir, &profile.id), &record)?;
        }
    }
    let kept = order;
    let mut order: Vec<String> = players.profiles.iter().map(|p| p.id.clone()).collect();
    order.extend(kept);
    extra.insert("version".into(), VERSION.into());
    extra.insert("active".into(), players.active.clone().into());
    extra.insert("order".into(), order.into());
    extra.insert("profiles".into(), serde_json::to_value(&players.profiles).or_error("error.internal")?);
    write_json(&game_dir.join(FILE), &extra)
}
