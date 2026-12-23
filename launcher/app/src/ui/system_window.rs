// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
//! The system's own window for choosing a file or a folder. The crate rfd answers "nothing chosen" also when no window could open (Linux
//! without a desktop portal and without zenity) and tells the difference only to the log it writes to; that is where it is read.

use crate::{Error, Result};
use log::{Level, LevelFilter, Log, Metadata, Record};
use std::cell::RefCell;
use std::path::{Path, PathBuf};

/// Keeps rfd's last error, for the thread that asked; all other crates' lines go nowhere, as before.
struct Listener;

thread_local!(static TROUBLE: RefCell<Option<String>> = const { RefCell::new(None) });

impl Log for Listener {
    fn enabled(&self, about: &Metadata) -> bool {
        about.level() == Level::Error && about.target().split("::").next() == Some("rfd")
    }

    fn log(&self, record: &Record) {
        if self.enabled(record.metadata()) {
            TROUBLE.set(Some(record.args().to_string()));
        }
    }

    fn flush(&self) {}
}

/// What `ask` answers; Err when rfd had no window to show.
fn heard(ask: impl FnOnce() -> Option<PathBuf>) -> Result<Option<PathBuf>> {
    if log::set_logger(&Listener).is_ok() {
        log::set_max_level(LevelFilter::Error);
    }
    TROUBLE.take();
    match (ask(), TROUBLE.take()) {
        (None, Some(trouble)) => Err(Error::new("picker.no_system").detail(trouble)),
        (chosen, _) => Ok(chosen),
    }
}

/// Blocks its thread until the window closes. Ok(None): the player chose nothing. `extensions` None: a folder is wanted.
pub(super) fn ask(title: &str, extensions: Option<&[&str]>, folder: &Path) -> Result<Option<PathBuf>> {
    let dialog = rfd::FileDialog::new().set_title(title).set_directory(folder);
    heard(|| match extensions {
        Some(extensions) => dialog.add_filter(extensions.join(", "), extensions).pick_file(),
        None => dialog.pick_folder(),
    })
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn no_window_is_told_from_nothing_chosen() {
        let chosen = || Some(PathBuf::from("/a"));
        assert_eq!(heard(|| None), Ok(None));
        assert_eq!(heard(chosen), Ok(chosen()));
        let failed = heard(|| {
            log::error!(target: "rfd::backend::xdg_desktop_portal", "Failed to pick file with zenity: not found");
            None
        });
        assert_eq!(failed.unwrap_err().key, "picker.no_system");
        // another part of the program, or another window
        let elsewhere = heard(|| {
            log::error!(target: "winit", "x");
            std::thread::spawn(|| log::error!(target: "rfd", "x")).join().unwrap();
            None
        });
        assert_eq!(elsewhere, Ok(None));
    }

    /// With the real crate: `env -i DBUS_SESSION_BUS_ADDRESS=unix:path=/nowhere PATH=/nowhere <test program> --ignored without_a_portal`.
    #[test]
    #[ignore = "opens the system's file window where there is one"]
    fn without_a_portal_and_zenity_the_player_is_told() {
        assert_eq!(std::env::var("PATH").as_deref(), Ok("/nowhere"), "see above");
        for extensions in [None, Some(&["nup"][..])] {
            let e = ask("Choose", extensions, Path::new("/")).unwrap_err();
            eprintln!("{}", e.log_line());
            assert_eq!(e.key, "picker.no_system");
        }
    }
}
