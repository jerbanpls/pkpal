// SPDX-License-Identifier: GPL-3.0-or-later
// From Recompia's launcher (profiles.rs, GPL-3.0-or-later), reshaped by PKPal.
//! The profiles: `profiles.json` (version 2) and `profiles/<id>/` (store.rs). A profile is a second save folder inside the same
//! save folder. Without profiles.json nothing is written. Removing a profile never removes its save.

use super::store::{self, DEFAULT_ID, MAX_NAME};
use super::{read_ini, scope};
use crate::ini::Ini;
use crate::{paths, Error, Result};
use serde::{Deserialize, Serialize};
use std::path::Path;

/// nn::account::Nickname holds 32 bytes.
const MAX_NICK_BYTES: usize = 32;

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct Profile {
    /// The name of its folder; never changes.
    pub id: String,
    /// At most 24 characters.
    pub name: String,
    /// Who the save belongs to: 32 hex digits; empty: the game's built-in user.
    pub uid: String,
    /// The name others see in the game.
    pub nickname: String,
    /// Who this player is in Link Play: 32 hex digits.
    pub net_uid: String,
}

impl Profile {
    /// The one that holds the save from before there were profiles: it cannot be removed.
    pub fn is_first(&self) -> bool {
        self.id == DEFAULT_ID
    }
}

/// At least one profile, always.
#[derive(Clone, Debug, PartialEq, Deserialize)]
pub struct Players {
    pub active: String,
    pub profiles: Vec<Profile>,
}

impl Players {
    pub fn active(&self) -> &Profile {
        self.profiles.iter().find(|p| p.id == self.active).unwrap_or(&self.profiles[0])
    }

    fn get(&self, id: &str) -> Option<&Profile> {
        self.profiles.iter().find(|p| p.id == id)
    }
}

pub(super) fn stored(game_dir: &Path) -> Players {
    store::load(game_dir)
}

/// An install without profiles answers with the one player it has; nothing is written.
pub fn load(game_dir: &Path) -> Result<Players> {
    Ok(store::load(game_dir))
}

fn clean_name(raw: &str) -> Result<String> {
    let name = raw.trim();
    if name.is_empty() {
        Err(Error::new("players.name_empty"))
    } else if name.chars().count() > MAX_NAME {
        Err(Error::new("players.name_long").with("max", MAX_NAME))
    } else if name.chars().any(char::is_control) {
        Err(Error::new("players.name_control"))
    } else {
        Ok(name.to_string())
    }
}

fn nickname_of(name: &str) -> String {
    let mut out = String::new();
    for c in name.chars() {
        if out.len() + c.len_utf8() > MAX_NICK_BYTES {
            break;
        }
        out.push(c);
    }
    out
}

fn free_name(players: &Players, name: &str, except: Option<&str>) -> Result<()> {
    match players.profiles.iter().any(|p| Some(p.id.as_str()) != except && p.name.eq_ignore_ascii_case(name)) {
        true => Err(Error::new("players.name_taken").with_private("name", name)),
        false => Ok(()),
    }
}

fn unknown(wanted: &str) -> Error {
    Error::new("players.unknown").with_private("name", wanted)
}

/// The new player's profile becomes the active one; its save begins empty.
pub fn add(game_dir: &Path, name: &str) -> Result<Players> {
    super::idle()?;
    let name = clean_name(name)?;
    let mut players = store::load(game_dir);
    free_name(&players, &name, None)?;
    take_over_shared(game_dir, &players)?;
    let uid = store::new_uid(&store::taken(&players))?;
    let mut others = store::taken(&players);
    others.push(uid.clone());
    let net_uid = store::new_uid(&others)?;
    let id = format!("p{}", &uid[..8]);
    scope::seed_new_player(game_dir, &players.active().id, &id)?;
    players.profiles.push(Profile { id: id.clone(), nickname: nickname_of(&name), name, uid, net_uid });
    players.active = id;
    store::save(game_dir, &mut players)?;
    apply_active(game_dir)?;
    Ok(players)
}

pub fn rename(game_dir: &Path, id: &str, name: &str) -> Result<Players> {
    let name = clean_name(name)?;
    let mut players = store::load(game_dir);
    free_name(&players, &name, Some(id))?;
    let p = players.profiles.iter_mut().find(|p| p.id == id).ok_or_else(|| unknown(id))?;
    // the nickname follows the name unless the player set one of their own
    if p.nickname.is_empty() || p.nickname == nickname_of(&p.name) {
        p.nickname = nickname_of(&name);
    }
    p.name = name;
    store::save(game_dir, &mut players)?;
    Ok(players)
}

/// Takes the profile from the list. Its save stays on the disk; the text says so before.
pub fn remove(game_dir: &Path, id: &str) -> Result<Players> {
    super::idle()?;
    let mut players = store::load(game_dir);
    if players.get(id).ok_or_else(|| unknown(id))?.is_first() {
        return Err(Error::new("players.first"));
    }
    players.profiles.retain(|p| p.id != id);
    if players.profiles.is_empty() {
        return Err(Error::new("players.first"));
    }
    if players.active == id {
        players.active = players.profiles[0].id.clone();
    }
    store::save(game_dir, &mut players)?;
    apply_active(game_dir)?;
    Ok(players)
}

/// The shape of a profile id: the first profile's, or "p" and 8 lower-case hex digits.
fn is_id(s: &str) -> bool {
    s == DEFAULT_ID || s.strip_prefix('p').is_some_and(|h| h.len() == 8 && h.bytes().all(|b| matches!(b, b'0'..=b'9' | b'a'..=b'f')))
}

/// An id first (so a profile named "Default" cannot take the first one's shortcut), then the exact name, then any case.
fn find<'a>(players: &'a Players, wanted: &str) -> Result<&'a Profile> {
    let wanted = wanted.trim();
    if let Some(p) = players.get(wanted).filter(|_| is_id(wanted)) {
        return Ok(p);
    }
    if let Some(p) = players.profiles.iter().find(|p| p.name == wanted) {
        return Ok(p);
    }
    let lower = wanted.to_lowercase();
    let same: Vec<&Profile> = players.profiles.iter().filter(|p| p.name.to_lowercase() == lower).collect();
    match same[..] {
        [p] => Ok(p),
        [] => players.get(wanted).ok_or_else(|| unknown(wanted)),
        _ => Err(Error::new("players.ambiguous").with_private("name", wanted)),
    }
}

/// `wanted`: an id, or a name in any case. Refused while the game runs.
pub fn select(game_dir: &Path, wanted: &str) -> Result<Players> {
    super::idle()?;
    let mut players = store::load(game_dir);
    let id = find(&players, wanted)?.id.clone();
    if store::exists(game_dir) {
        players.active = id;
        store::save(game_dir, &mut players)?;
        apply_active(game_dir)?;
    }
    Ok(players)
}

/// Before pkp.ini names a player's files, the player has them: one without a player.ini played before the files were split.
fn take_over_shared(game_dir: &Path, players: &Players) -> Result<()> {
    for p in players.profiles.iter().filter(|p| store::safe_id(&p.id)) {
        if !game_dir.join(store::rel(&p.id, store::PLAYER_INI)).exists() {
            scope::migrate_first_player(game_dir, &p.id)?;
        }
    }
    Ok(())
}

const POINTERS: [(&str, &str); 2] = [("player_controls", store::CONTROLS), ("player_ini", store::PLAYER_INI)];

/// Writes the active profile's uid, nickname, Link Play uid and file names into pkp.ini. Without profiles only stale file names
/// are removed. The file is not touched when nothing changes.
pub(crate) fn apply_active(game_dir: &Path) -> Result<()> {
    let path = game_dir.join(paths::PKP_INI);
    let seen = read_ini(&path);
    let mut wanted: Vec<(&str, &str, Option<String>)> = Vec::new();
    if store::exists(game_dir) {
        let players = store::load(game_dir);
        take_over_shared(game_dir, &players)?;
        let p = players.active();
        for (section, key, value) in [("account", "uid", &p.uid), ("account", "nickname", &p.nickname), ("net", "uid", &p.net_uid)] {
            let now = seen.get(section, key).unwrap_or_default();
            // an empty value makes no new line, but clears one another profile left
            if now.trim() != value.as_str() {
                wanted.push((section, key, Some(value.clone())));
            }
        }
        for (key, file) in POINTERS {
            let value = store::rel(&p.id, file);
            if seen.get("play", key).as_deref().map(str::trim) != Some(value.as_str()) {
                wanted.push(("play", key, Some(value)));
            }
        }
    } else {
        wanted.extend(POINTERS.iter().filter(|(key, _)| seen.get("play", key).is_some()).map(|(key, _)| ("play", *key, None)));
    }
    if wanted.is_empty() {
        return Ok(());
    }
    let mut ini = Ini::read(&path)?;
    for (section, key, value) in wanted {
        match value {
            Some(v) => ini.set(section, key, &v),
            None => {
                ini.remove(section, key);
            }
        }
    }
    ini.write(&path)
}

#[cfg(test)]
#[path = "list_tests.rs"]
mod tests;
