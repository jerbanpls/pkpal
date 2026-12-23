// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
//! Where things are. Names inside the game folder are those of the earlier test builds, so that an existing folder goes on working.

use crate::config::Config;
use crate::ini::Ini;
use crate::platform;
use std::path::{Path, PathBuf};

pub const APP_ID: &str = "io.github.jerbanpls.pkpal";
/// The project's page.
pub const PROJECT: &str = "https://github.com/jerbanpls/pkpal";

pub const PKP_INI: &str = "pkp.ini";
pub const CONTROLS_INI: &str = "controls.ini";
/// The unpacked game files, in the game folder.
pub const DUMP_DIR: &str = "nup_dump";
pub const SHADER_CACHE: &str = "shader_cache";

/// RecompLauncher keeps this install: it updates it and names the settings folder, and the game lives beside the launcher.
pub fn managed() -> bool {
    std::env::var_os("RECOMPLAUNCHER").is_some_and(|v| v == "1")
}

fn env_path(name: &str) -> Option<PathBuf> {
    std::env::var_os(name).filter(|v| !v.is_empty()).map(PathBuf::from)
}

pub fn program() -> PathBuf {
    std::env::current_exe().unwrap_or_default()
}

pub fn program_dir() -> PathBuf {
    program().parent().map(Path::to_path_buf).unwrap_or_default()
}

/// None on a system without a home folder.
pub fn config_file() -> Option<PathBuf> {
    let kept = if managed() { env_path("RECOMPLAUNCHER_DATA") } else { None };
    Some(kept.or_else(|| Some(dirs::config_dir()?.join(APP_ID)))?.join("launcher.json"))
}

/// The launcher's own files that are no settings: logs, a downloaded update.
pub fn data_dir() -> PathBuf {
    dirs::data_local_dir().unwrap_or_else(std::env::temp_dir).join(APP_ID)
}

pub fn log_dir() -> PathBuf {
    data_dir().join("logs")
}

/// What the package brings for Set up: Python, Zig, the shader translator, the build scripts.
pub fn tools_dir() -> PathBuf {
    platform::tools_dir(&program_dir())
}

/// Where a new player's game goes.
pub fn default_game_dir() -> PathBuf {
    platform::default_game_dir(&program_dir())
}

pub fn game_dir(cfg: &Config) -> PathBuf {
    match cfg.game_dir.trim() {
        chosen if chosen.is_empty() || managed() => default_game_dir(),
        chosen => PathBuf::from(chosen),
    }
}

pub fn game_exe(game_dir: &Path) -> PathBuf {
    game_dir.join(platform::GAME_EXE)
}

pub fn runtime_lib(game_dir: &Path) -> PathBuf {
    game_dir.join(platform::RUNTIME_LIB)
}

/// The folder with all players' saves, by the game's own rule: NXRT_FS_SAVE_DIR, else `[fs] save_dir` of pkp.ini, else `save`. The
/// game takes another folder when `save_dir` is empty, so play/start.rs always writes it.
pub fn save_dir(game_dir: &Path) -> PathBuf {
    // tests never follow the variable: it may name a real save
    let forced = if cfg!(test) { None } else { env_path("NXRT_FS_SAVE_DIR") };
    // a stray byte that is no UTF-8 must not make the folder another one
    let of_ini = || {
        let text = std::fs::read(game_dir.join(PKP_INI)).ok()?;
        Ini::parse(&String::from_utf8_lossy(&text)).get("fs", "save_dir").filter(|v| !v.trim().is_empty()).map(PathBuf::from)
    };
    game_dir.join(forced.or_else(of_ini).unwrap_or_else(|| "save".into()))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn the_save_folder_follows_pkp_ini() {
        let dir = crate::fsutil::TestDir::new("paths");
        let with = |text: &str| {
            std::fs::write(dir.join(PKP_INI), text).unwrap();
            save_dir(&dir)
        };
        assert_eq!(save_dir(&dir), dir.join("save"));
        assert_eq!(with("[fs]\nsave_dir =\n"), dir.join("save"));
        std::fs::write(dir.join(PKP_INI), b"; caf\xe9\n[fs]\nsave_dir = own\n").unwrap();
        assert_eq!(save_dir(&dir), dir.join("own"));
        assert_eq!(with("[fs]\nsave_dir = my saves ; here\n"), dir.join("my saves"));
        let elsewhere = std::env::temp_dir().join("elsewhere");
        assert_eq!(with(&format!("[fs]\nsave_dir = {}\n", elsewhere.display())), elsewhere);
    }
}
