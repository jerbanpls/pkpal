// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
//! The launcher's own settings, `launcher.json` in the settings folder under PKPal's id. The game's settings are in pkp.ini and
//! controls.ini (players/settings.rs). A key this launcher does not know is skipped quietly.

use crate::{fsutil, log, paths, Error, Explain, Result};
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::sync::{Mutex, PoisonError};

/// The id of the launcher PKPal's earlier test builds shared with Recompia. Its file is only read when the player asks for it.
const EARLIER_ID: &str = "org.pkp-recomp.launcher";

#[derive(Serialize, Deserialize, Clone, Debug, Default, PartialEq)]
#[serde(default)]
pub struct Config {
    /// The unpacked game files, or the player's own folder of them.
    pub dump_dir: String,
    /// Empty: `paths::default_game_dir`.
    pub game_dir: String,
    /// Set up with fewer cores.
    pub gentle_build: bool,
    pub minimize_on_play: bool,
    /// Ask for a new version at the start. Off until the player switches it on.
    pub update_check: bool,
    /// Use the Cloud Islands server named in pkp.ini. Off until the player switches it on.
    pub cloud_islands: bool,
    /// A code of `i18n::LANGUAGES`; empty: the system's.
    pub language: String,
    pub look: Look,
    pub icon: Icon,
    pub window: Option<Window>,
}

#[derive(Serialize, Deserialize, Clone, Copy, Debug, Default, PartialEq, Eq)]
#[serde(rename_all = "lowercase")]
pub enum Look {
    #[default]
    System,
    Dark,
    Light,
}

/// PKPal's picture (care/icon.rs). A name this launcher does not know, from a newer one, is the leaf.
#[derive(Serialize, Clone, Copy, Debug, Default, PartialEq, Eq)]
#[serde(rename_all = "lowercase")]
pub enum Icon {
    #[default]
    Leaf,
    Flower,
    Bouquet,
    /// The P of the PKPal logo.
    Pal,
}

impl Icon {
    pub const ALL: [Icon; 4] = [Icon::Leaf, Icon::Flower, Icon::Bouquet, Icon::Pal];
}

impl<'de> Deserialize<'de> for Icon {
    fn deserialize<D: serde::Deserializer<'de>>(from: D) -> std::result::Result<Icon, D::Error> {
        let written = serde_json::Value::deserialize(from)?;
        Ok(Icon::ALL.into_iter().find(|icon| serde_json::to_value(icon).is_ok_and(|name| name == written)).unwrap_or_default())
    }
}

/// How large the window was. Not where: Wayland does not say, and a screen may be gone.
#[derive(Serialize, Deserialize, Clone, Copy, Debug, PartialEq)]
pub struct Window {
    pub width: f32,
    pub height: f32,
    #[serde(default)]
    pub maximized: bool,
}

/// The defaults when there is no file.
pub fn load(file: &Path) -> Result<Config> {
    let fail = |detail: String| Error::new("error.read_settings").with("file", file.display()).detail(detail);
    match std::fs::read(file) {
        Ok(bytes) => serde_json::from_slice(&bytes).map_err(|e| fail(e.to_string())),
        Err(e) if e.kind() == std::io::ErrorKind::NotFound => Ok(Config::default()),
        Err(e) => Err(fail(e.to_string())),
    }
}

/// What the file says now; None: it is not there or does not read, and the settings in memory go on counting.
pub fn written(file: &Path) -> Option<Config> {
    if file.is_file() { load(file).ok() } else { None }
}

pub fn save(file: &Path, cfg: &Config) -> Result<()> {
    let text = serde_json::to_string_pretty(cfg).or_error("error.internal")?;
    fsutil::write_atomic(file, text.as_bytes()).or_error("error.save_settings").map_err(|e| e.with("file", file.display()))
}

/// One change to the file, whatever another part of the launcher has written to it meanwhile: a job (Set up keeps `dump_dir`) and the
/// window both save this way. `otherwise`: what to begin with when the file is not there or does not read. Returns the changed
/// settings also when they could not be saved.
pub fn update(file: &Path, otherwise: &Config, change: impl FnOnce(&mut Config)) -> (Config, Result<()>) {
    static ONE_AT_A_TIME: Mutex<()> = Mutex::new(());
    let _turn = ONE_AT_A_TIME.lock().unwrap_or_else(PoisonError::into_inner);
    let mut cfg = written(file).unwrap_or_else(|| otherwise.clone());
    change(&mut cfg);
    let saved = save(file, &cfg);
    (cfg, saved)
}

/// The settings for a start of the launcher. A file that does not read is copied aside, because the next save replaces it, and the
/// error is for the player to see; the command line stops on it.
pub fn load_or_default() -> (Config, Option<Error>) {
    let Some(file) = paths::config_file() else { return (Config::default(), Some(Error::new("error.no_home"))) };
    match load(&file) {
        Ok(cfg) => (cfg, None),
        Err(e) => {
            log::line("config", &e.log_line());
            let _ = std::fs::copy(&file, file.with_file_name(format!("launcher.json.damaged-{}", fsutil::file_stamp())));
            (Config::default(), Some(e))
        }
    }
}

/// The settings file of an earlier test build or of Recompia, if there is one. Only offer it ("Use my existing game folder").
pub fn earlier_file() -> Option<PathBuf> {
    Some(dirs::config_dir()?.join(EARLIER_ID).join("launcher.json")).filter(|p| p.is_file())
}

/// What is taken over from it, once the player said yes; the file stays as it is. An empty `game_dir` there meant that launcher's own
/// folder, which the file does not name: ask the player.
pub fn load_earlier(file: &Path) -> Result<Config> {
    let Config { dump_dir, game_dir, gentle_build, minimize_on_play, update_check, cloud_islands, .. } = load(file)?;
    Ok(Config { dump_dir, game_dir, gentle_build, minimize_on_play, update_check, cloud_islands, ..Config::default() })
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn settings_come_back_and_a_missing_file_is_a_new_player() {
        let dir = fsutil::TestDir::new("config");
        let file = dir.join("sub/launcher.json");
        assert_eq!(load(&file).unwrap(), Config::default());
        let window = Some(Window { width: 1200.0, height: 700.0, maximized: true });
        let cfg = Config { game_dir: "g".into(), look: Look::Light, window, ..Config::default() };
        save(&file, &cfg).unwrap();
        assert_eq!(load(&file).unwrap(), cfg);
    }

    #[test]
    fn the_icon_is_the_leaf_until_another_known_one_is_chosen() {
        let dir = fsutil::TestDir::new("icon");
        let file = dir.join("launcher.json");
        assert_eq!(Config::default().icon, Icon::Leaf);
        for icon in Icon::ALL {
            save(&file, &Config { icon, ..Config::default() }).unwrap();
            assert_eq!(load(&file).unwrap().icon, icon);
        }
        for text in [r#"{"game_dir":"g"}"#, r#"{"game_dir":"g","icon":"tree"}"#, r#"{"game_dir":"g","icon":7}"#, r#"{"game_dir":"g","icon":null}"#] {
            std::fs::write(&file, text).unwrap();
            assert_eq!(load(&file).unwrap(), Config { game_dir: "g".into(), ..Config::default() }, "{text}");
        }
    }

    #[test]
    fn a_new_player_is_never_online_by_default() {
        let new = Config::default();
        assert!(!new.update_check && !new.cloud_islands);
    }

    #[test]
    fn only_the_listed_keys_of_an_earlier_file_are_taken() {
        let dir = fsutil::TestDir::new("earlier");
        let file = dir.join("launcher.json");
        let text = r#"{"dump_dir":"d","game_dir":"g","gentle_build":true,"channel":"testing","theme":"a/b","window":{"x":1,"y":2,"width":3,"height":4}}"#;
        std::fs::write(&file, text).unwrap();
        let taken = load_earlier(&file).unwrap();
        assert_eq!(taken, Config { dump_dir: "d".into(), game_dir: "g".into(), gentle_build: true, ..Config::default() });
        assert_eq!(std::fs::read_to_string(&file).unwrap(), text);
    }

    #[test]
    fn a_damaged_file_is_an_error() {
        let dir = fsutil::TestDir::new("damaged");
        std::fs::write(dir.join("a"), "{").unwrap();
        assert!(load(&dir.join("a")).is_err());
    }
}
