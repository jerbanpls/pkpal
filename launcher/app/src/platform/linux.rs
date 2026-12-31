// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors

use super::{unix, Priority};
use std::os::unix::process::CommandExt;
use std::path::{Path, PathBuf};
use std::process::{Child, Command};

pub use unix::{attach_console, catch_interrupt, killed, language_of_environment as system_language, wake_pointer, Group};

pub const OS_NAME: &str = "Linux";
pub const GAME_EXE: &str = "pkp";
pub const RUNTIME_LIB: &str = "libpkp_rt.so";
pub const LINK_LIB: &str = RUNTIME_LIB;
pub const PYTHON: &str = "linux/python/bin/python3";
pub const ZIG: Option<&str> = Some("linux/zig/zig");
/// The shader translator of the package, and what the translator calls this system.
pub const HARNESS: &str = "harness/spirv_harness";
pub const HARNESS_HOST: &str = "desktop";
pub const OPENER: &str = "xdg-open";

pub fn tools_dir(program_dir: &Path) -> PathBuf {
    program_dir.join("tools")
}

/// The other files beside the game come with its link (pkp_build.py).
pub fn beside_game(program_dir: &Path) -> Vec<(PathBuf, &'static str)> {
    let sdk = tools_dir(program_dir).join("build").join("sdk");
    [RUNTIME_LIB].map(|name| (sdk.join(name), name)).to_vec()
}

pub fn default_game_dir(program_dir: &Path) -> PathBuf {
    program_dir.to_path_buf()
}

/// Only a Mac has iCloud Drive as a part of the system.
pub fn icloud_folders() -> Vec<PathBuf> {
    Vec::new()
}

pub fn game_mode() -> bool {
    std::env::var_os("GAMESCOPE_WAYLAND_DISPLAY").is_some() || std::env::var_os("XDG_CURRENT_DESKTOP").is_some_and(|d| d == "gamescope")
}

pub fn spawn(command: &mut Command, priority: Priority) -> std::io::Result<(Child, Group)> {
    unix::group_leader(command, priority);
    let launcher = std::process::id() as libc::pid_t;
    // SAFETY: open, write, close, prctl and getppid are allowed between fork and exec
    unsafe {
        command.pre_exec(move || {
            if priority != Priority::Normal {
                // if memory runs out all the same, the system ends a tool and not the player's desktop; without it the tool works too
                let file = libc::open(c"/proc/self/oom_score_adj".as_ptr(), libc::O_WRONLY | libc::O_CLOEXEC);
                if file >= 0 {
                    libc::write(file, c"500".as_ptr().cast(), 3);
                    libc::close(file);
                }
            }
            if libc::prctl(libc::PR_SET_PDEATHSIG, libc::SIGTERM as libc::c_ulong) != 0 {
                return Err(std::io::Error::last_os_error());
            }
            // gone before the line above: that signal will not come any more
            if libc::getppid() != launcher {
                return Err(std::io::Error::from_raw_os_error(libc::ESRCH));
            }
            Ok(())
        });
    }
    Ok((command.spawn()?, Group))
}

pub const STEAM_PROCESSES: [&str; 2] = ["steam", "steamwebhelper"];
pub const CAN_REPLACE_ITSELF: bool = true;

pub use unix::{pc_name, tar};

pub fn package_suffix() -> String {
    format!("-linux-{}.tar.gz", std::env::consts::ARCH)
}

/// The Steam installs of this player, the Flatpak one too.
pub fn steam_roots(home: &Path) -> Vec<PathBuf> {
    [".local/share/Steam", ".steam/steam", ".var/app/com.valvesoftware.Steam/.local/share/Steam"].map(|p| home.join(p)).to_vec()
}

pub fn menu_entry_path() -> Option<PathBuf> {
    Some(dirs::data_dir()?.join("applications/io.github.jerbanpls.pkpal.desktop"))
}

/// A path as the Exec line wants it: quoted, with its special characters escaped, and escaped once more as a value of the file.
fn exec_word(path: &Path) -> String {
    let mut word = String::from("\"");
    for c in path.display().to_string().chars() {
        match c {
            '\\' => word.push_str("\\\\\\\\"),
            '"' | '`' | '$' => {
                word.push_str("\\\\");
                word.push(c);
            }
            '%' => word.push_str("%%"),
            c => word.push(c),
        }
    }
    word + "\""
}

pub fn write_menu_entry(file: &Path, program: &Path, icon: &Path) -> std::io::Result<()> {
    let plain = |p: &Path| p.display().to_string().replace('\\', "\\\\");
    if [program, icon].iter().any(|p| p.display().to_string().contains(['\n', '\r'])) {
        return Err(std::io::Error::new(std::io::ErrorKind::InvalidInput, "a line break in a path"));
    }
    let text = format!(
        "[Desktop Entry]\nType=Application\nName=PKPal\nExec={}\nIcon={}\nTerminal=false\nCategories=Game;\n",
        exec_word(program),
        plain(icon)
    );
    crate::fsutil::write_atomic(file, text.as_bytes())
}
