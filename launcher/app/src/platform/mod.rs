// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
//! Everything that differs between systems. No other folder may ask which system it runs on (a test looks): it calls a function from
//! here, and each of linux.rs, macos.rs and windows.rs has that function with the same signature. What Linux and macOS share is in
//! unix.rs.

use std::path::{Path, PathBuf};
use std::process::{Child, Command};
use std::sync::atomic::{AtomicBool, Ordering};

/// Plain facts about this PC (adapters, memory, free space, processor, Vulkan loader). There is one copy.
pub mod this_pc;

#[cfg_attr(windows, path = "windows.rs")]
#[cfg_attr(target_os = "macos", path = "macos.rs")]
#[cfg_attr(not(any(windows, target_os = "macos")), path = "linux.rs")]
mod system;
#[cfg(unix)]
mod unix;

/// `OS_NAME`: for the log. `GAME_EXE`: its name in the game folder. `LINK_LIB`: the file in tools/build/sdk that
/// pkp_build.py links the game with. `PYTHON`, `ZIG`: programs in the tools folder;
/// no Zig on macOS, where Apple's compiler builds the game.
pub use system::{GAME_EXE, HARNESS, HARNESS_HOST, LINK_LIB, OS_NAME, PYTHON, ZIG};

/// `tools_dir(program_dir: &Path) -> PathBuf` and `default_game_dir(program_dir: &Path) -> PathBuf`; use the ones in `paths`.
pub use system::{default_game_dir, tools_dir};

/// `beside_game(program_dir: &Path) -> Vec<(PathBuf, &'static str)>`: files and folders of the package the game needs beside it, with
/// their names there (build/beside.rs).
pub use system::beside_game;

/// `game_mode() -> bool`: Steam's Game Mode on a handheld. The window fills the screen, is drawn for a pad, and there is no file
/// window of the system.
pub use system::game_mode;

/// `system_language() -> Option<String>`: as the system writes it, `de_DE.UTF-8` or `de-DE`.
pub use system::system_language;

/// `attach_console()`: a command line mode prints in the terminal it was started from. Only Windows needs it.
pub use system::attach_console;

/// `killed(status: ExitStatus) -> bool`: the system ended this program, as it does when memory runs out.
pub use system::killed;

/// `wake_pointer()`: after the game's window gave way to ours, Windows reports no move for a mouse that rests, and winit drops the clicks
/// of a mouse it has seen no move of. One pixel to the side is a move. Nothing on the other systems.
pub use system::wake_pointer;

/// iCloud Drive keeps this folder, or will once it is made: it may rename or take away files while the game writes them. Reads the disk.
pub fn in_icloud(folder: &Path) -> bool {
    inside(folder, &system::icloud_folders())
}

/// Links are followed: Desktop and Documents may be links into the drive, or the drive may hold links to them.
fn inside(folder: &Path, places: &[PathBuf]) -> bool {
    let Some(folder) = folder.ancestors().find_map(|part| part.canonicalize().ok()) else { return false };
    places.iter().filter_map(|place| place.canonicalize().ok()).any(|place| folder.starts_with(place))
}

/// The game runs, started by this launcher or not.
pub fn game_running() -> bool {
    this_pc::program_running(GAME_EXE)
}

/// Opens a folder in the file manager, or a file in its program.
pub fn open_path(path: &Path) -> std::io::Result<()> {
    open(path.as_os_str())
}

/// Opens a page in the browser. Only https: what is opened may come from a list on the internet.
pub fn open_url(url: &str) -> std::io::Result<()> {
    if !url.starts_with("https://") {
        return Err(std::io::Error::new(std::io::ErrorKind::InvalidInput, "not an https address"));
    }
    open(url.as_ref())
}

fn open(target: &std::ffi::OsStr) -> std::io::Result<()> {
    let mut opener = Command::new(system::OPENER).arg(target).spawn()?;
    std::thread::spawn(move || opener.wait()); // no zombie while the launcher runs
    Ok(())
}

static INTERRUPTED: AtomicBool = AtomicBool::new(false);

/// From now on Ctrl+C (and a polite request to end) sets `interrupted` instead of ending the program.
pub fn catch_interrupt() {
    system::catch_interrupt(&INTERRUPTED);
}

pub fn interrupted() -> bool {
    INTERRUPTED.load(Ordering::SeqCst)
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Priority {
    Normal,
    /// The PC stays usable beside it.
    Low,
    /// Only what nobody else wants.
    Idle,
}

/// A program that works for the launcher: Python, the compilers it starts, the shader tools. It ends with the launcher, however that
/// ends, and all it started ends with it: a build left behind would write into the folder of the next one. Never for the game, which
/// a player may go on playing after closing the launcher.
///
/// Linux: when the launcher crashes, the system ends the tool as soon as the *thread* that started it is gone, so start and wait for
/// a tool on the same thread. macOS has nothing for a crash; the tools end at a normal close only.
pub struct Tool {
    child: Child,
    group: system::Group,
}

impl Tool {
    pub fn spawn(command: &mut Command, priority: Priority) -> std::io::Result<Tool> {
        let (child, group) = system::spawn(command, priority)?;
        Ok(Tool { child, group })
    }

    /// For its pipes, `try_wait` and `wait`.
    pub fn child(&mut self) -> &mut Child {
        &mut self.child
    }

    /// The system ended the tool itself: what it started ends too, for it could go on and hold the tool's pipes and memory. True: that
    /// was the case. For a tool that has not been waited for.
    pub fn stop_orphans(&mut self) -> bool {
        let killed = matches!(self.child.try_wait(), Ok(Some(status)) if killed(status));
        if killed {
            self.group.stop_rest(&self.child);
        }
        killed
    }

    /// Ends it and all it started, and returns when they are gone; harmless when it is done.
    pub fn stop(&mut self) {
        if matches!(self.child.try_wait(), Ok(None)) {
            self.group.stop(&mut self.child);
            let _ = self.child.wait();
        }
    }
}

impl Drop for Tool {
    fn drop(&mut self) {
        self.stop();
    }
}

#[cfg(all(test, unix))]
mod tests {
    use super::*;
    use std::io::{BufRead, BufReader};
    use std::process::Stdio;

    #[test]
    fn a_stopped_tool_takes_its_children_along() {
        // the shell ignores the polite signal, its child prints its number and sleeps
        let script = "trap '' TERM; sh -c 'echo $$; exec sleep 60' & wait; wait; sleep 60";
        let mut tool = Tool::spawn(Command::new("sh").args(["-c", script]).stdout(Stdio::piped()), Priority::Low).unwrap();
        let mut line = String::new();
        BufReader::new(tool.child().stdout.take().unwrap()).read_line(&mut line).unwrap();
        let grandchild: i32 = line.trim().parse().unwrap();
        drop(tool);
        std::thread::sleep(std::time::Duration::from_millis(200));
        // SAFETY: signal 0 only asks whether the process is there
        assert_eq!(unsafe { libc::kill(grandchild, 0) }, -1);
    }

    #[test]
    fn a_folder_is_inside_through_links_too() {
        let dir = crate::fsutil::TestDir::new("inside");
        let (drive, documents) = (dir.join("drive"), dir.join("Documents"));
        std::fs::create_dir_all(&drive).unwrap();
        std::fs::create_dir_all(documents.join("PKPal")).unwrap();
        std::os::unix::fs::symlink(&documents, drive.join("Documents")).unwrap();
        let places = [drive.clone(), drive.join("Documents"), drive.join("Desktop")];
        assert!(inside(&drive.join("not yet/save"), &places));
        assert!(inside(&documents.join("PKPal/save"), &places));
        assert!(!inside(&dir.join("elsewhere/save"), &places));
        assert!(!inside(&documents, &[]));
    }

    #[test]
    fn only_https_is_opened() {
        assert!(open_url("file:///etc/passwd").is_err());
        assert!(open_url("http://example.org").is_err());
    }
}

/// For care/: `STEAM_PROCESSES` (names of a running Steam), `steam_roots(home)`; `menu_entry_path()` (None: the system needs none) and
/// `write_menu_entry(file, program, icon)`; `pc_name()`; for the update `CAN_REPLACE_ITSELF`, `package_suffix()` (the end of the
/// release's file name for this system) and `tar()`.
pub use system::{menu_entry_path, package_suffix, pc_name, steam_roots, tar, write_menu_entry, CAN_REPLACE_ITSELF, STEAM_PROCESSES};
