// SPDX-License-Identifier: GPL-3.0-or-later
// From Recompia's launcher (player_settings.rs, GPL-3.0-or-later), split off by PKPal.
//! Which keys are the player's and which the PC's, from the runtime's generated schemas, and the player's first own files.
//! Copy, never move: an older release reads the shared files only.

use super::{read_ini, store};
use crate::ini::Ini;
use crate::{paths, Result};
use serde_json::Value;
use std::path::Path;
use std::sync::OnceLock;

const CONTROLS_SCHEMA: &str = include_str!("../../../../runtime/docs/controls_schema.json");
const PKP_SCHEMA: &str = include_str!("../../../../runtime/docs/pkp_ini_schema.json");
/// The game's own section of pkp.ini, the only one with player keys.
const GAME_SECTION: &str = "pkp";

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub(super) enum Scope {
    Pc,
    Player,
    /// every file has its own ([meta] of controls.ini)
    File,
}

impl Scope {
    fn of(word: &str) -> Option<Scope> {
        match word {
            "pc" => Some(Scope::Pc),
            "player" => Some(Scope::Player),
            "file" => Some(Scope::File),
            _ => None,
        }
    }
}

fn parsed(text: &'static str, cell: &'static OnceLock<Value>) -> &'static Value {
    cell.get_or_init(|| serde_json::from_str(text).unwrap_or_default())
}

fn section_rows<'a>(schema: &'a Value, section: &str) -> Option<&'a Vec<Value>> {
    let sections = schema.get("sections")?.as_array()?;
    let found = sections.iter().find(|s| s.get("name").and_then(Value::as_str) == Some(section))?;
    found.get("keys")?.as_array()
}

fn key_scope(schema: &Value, section: &str, key: &str) -> Option<Scope> {
    let row = section_rows(schema, section)?.iter().find(|k| k.get("key").and_then(Value::as_str) == Some(key))?;
    Scope::of(row.get("scope")?.as_str()?)
}

pub(super) fn controls_scope(section: &str, key: Option<&str>) -> Scope {
    static CELL: OnceLock<Value> = OnceLock::new();
    let schema = parsed(CONTROLS_SCHEMA, &CELL);
    let (section, key) = (section.to_ascii_lowercase(), key.map(str::to_ascii_lowercase));
    if let Some(found) = key.as_deref().and_then(|k| key_scope(schema, &section, k)) {
        return found;
    }
    let scopes = schema.get("section_scopes").and_then(Value::as_object);
    let word = scopes.and_then(|m| m.get(&section).or_else(|| section.strip_prefix("bindings.").and_then(|_| m.get("bindings.*"))));
    word.and_then(Value::as_str).and_then(Scope::of).unwrap_or(Scope::Pc)
}

fn pkp_schema() -> &'static Value {
    static CELL: OnceLock<Value> = OnceLock::new();
    parsed(PKP_SCHEMA, &CELL)
}

/// The rows of the game's own section.
pub(super) fn game_rows() -> &'static [Value] {
    section_rows(pkp_schema(), GAME_SECTION).map_or(&[], Vec::as_slice)
}

pub(super) fn pkp_scope(section: &str, key: &str) -> Scope {
    let (section, key) = (section.to_ascii_lowercase(), key.to_ascii_lowercase());
    match section == GAME_SECTION && key_scope(pkp_schema(), &section, &key) == Some(Scope::Player) {
        true => Scope::Player,
        false => Scope::Pc,
    }
}

/// The player's sections and keys of a controls.ini, and [meta].
pub(super) fn controls_player_part(ini: &Ini) -> Ini {
    ini.filtered(|s, k| !s.is_empty() && matches!(controls_scope(s, k), Scope::Player | Scope::File))
}

/// A new player starts with `from`'s controls and an empty player.ini: every [pkp] key reads its default.
pub(super) fn seed_new_player(game_dir: &Path, from: &str, to: &str) -> Result<()> {
    let ini = game_dir.join(store::rel(to, store::PLAYER_INI));
    if !ini.exists() {
        Ini::empty().write(&ini)?;
    }
    let controls = game_dir.join(store::rel(to, store::CONTROLS));
    if controls.exists() {
        return Ok(());
    }
    let own = game_dir.join(store::rel(from, store::CONTROLS));
    let source = if own.is_file() { own } else { game_dir.join(paths::CONTROLS_INI) };
    match source.is_file() {
        true => controls_player_part(&read_ini(&source)).write(&controls),
        false => Ok(()),
    }
}

/// A player of the time before the files were split gets copies of the shared files' player keys. Safe to run again.
pub(super) fn migrate_first_player(game_dir: &Path, id: &str) -> Result<()> {
    let ini = game_dir.join(store::rel(id, store::PLAYER_INI));
    if !ini.exists() {
        let shared = read_ini(&game_dir.join(paths::PKP_INI));
        shared.filtered(|s, k| k.is_some_and(|k| pkp_scope(s, k) == Scope::Player)).write(&ini)?;
    }
    let controls = game_dir.join(store::rel(id, store::CONTROLS));
    let shared = game_dir.join(paths::CONTROLS_INI);
    if !controls.exists() && shared.is_file() {
        controls_player_part(&read_ini(&shared)).write(&controls)?;
    }
    Ok(())
}
