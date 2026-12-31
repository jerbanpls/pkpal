// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors

use super::{unix, Priority};
use std::path::{Path, PathBuf};
use std::process::{Child, Command};

pub use unix::{attach_console, catch_interrupt, killed, wake_pointer, Group};

pub const OS_NAME: &str = "macOS";
pub const GAME_EXE: &str = "pkp";
pub const RUNTIME_LIB: &str = "libpkp_rt.dylib";
pub const LINK_LIB: &str = RUNTIME_LIB;
pub const PYTHON: &str = "macos/python/bin/python3";
pub const ZIG: Option<&str> = None;
/// The shader translator of the package, and what the translator calls this system.
pub const HARNESS: &str = "harness/spirv_harness";
pub const HARNESS_HOST: &str = "moltenvk";
pub const OPENER: &str = "open";

/// `PKPal.app/Contents` when the program runs from the app.
fn contents(program_dir: &Path) -> Option<&Path> {
    program_dir.parent().filter(|c| program_dir.ends_with("MacOS") && c.ends_with("Contents"))
}

/// Inside the app: macOS starts a downloaded app from a hidden copy, where nothing lies beside it.
pub fn tools_dir(program_dir: &Path) -> PathBuf {
    contents(program_dir).map_or_else(|| program_dir.join("tools"), |c| c.join("Resources/tools"))
}

/// The other files beside the game come with its link (pkp_build.py).
pub fn beside_game(program_dir: &Path) -> Vec<(PathBuf, &'static str)> {
    let sdk = tools_dir(program_dir).join("build").join("sdk");
    [RUNTIME_LIB, "libvulkan.1.dylib"].map(|name| (sdk.join(name), name)).to_vec()
}

/// Outside the app, which must not be written to.
pub fn default_game_dir(program_dir: &Path) -> PathBuf {
    let support = contents(program_dir).and_then(|_| dirs::data_dir());
    support.map_or_else(|| program_dir.to_path_buf(), |s| s.join("PKPal/game"))
}

/// iCloud Drive, and Desktop and Documents while it keeps those too: it then has them under their names.
pub fn icloud_folders() -> Vec<PathBuf> {
    let Some(drive) = dirs::home_dir().map(|home| home.join("Library/Mobile Documents")) else { return Vec::new() };
    let own = drive.join("com~apple~CloudDocs");
    vec![own.join("Desktop"), own.join("Documents"), drive]
}

pub fn game_mode() -> bool {
    false
}

/// A program started from the Finder gets no LANG.
pub fn system_language() -> Option<String> {
    let answer = Command::new("/usr/bin/defaults").args(["read", "-g", "AppleLocale"]).output().ok().filter(|o| o.status.success());
    answer.and_then(|o| String::from_utf8(o.stdout).ok()).map(|s| s.trim().to_string()).filter(|s| !s.is_empty()).or_else(unix::language_of_environment)
}

pub fn spawn(command: &mut Command, priority: Priority) -> std::io::Result<(Child, Group)> {
    unix::group_leader(command, priority);
    Ok((command.spawn()?, Group))
}

pub const STEAM_PROCESSES: [&str; 2] = ["steam_osx", "steamwebhelper"];
/// An app is replaced as a whole and may run from a read-only copy: the player does it.
pub const CAN_REPLACE_ITSELF: bool = false;

pub use unix::{pc_name, tar};

pub fn package_suffix() -> String {
    "-macos-aarch64.zip".into()
}

pub fn steam_roots(home: &Path) -> Vec<PathBuf> {
    vec![home.join("Library/Application Support/Steam")]
}

/// Apps are in the Applications folder; there is nothing to add.
pub fn menu_entry_path() -> Option<PathBuf> {
    None
}

pub fn write_menu_entry(_file: &Path, _program: &Path, _icon: &Path) -> std::io::Result<()> {
    Ok(())
}
