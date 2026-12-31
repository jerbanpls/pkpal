// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
//! Players of one install: profiles, their settings, saves and copies. The formats on disk are those of the earlier test builds, and
//! the game reads them too. Every function takes the game folder; what writes a save refuses while the game runs.

use crate::ini::Ini;
use crate::{Error, Result};
use std::path::Path;

pub mod account;
pub mod backup;
mod check;
pub mod export;
pub mod extras;
pub mod import;
pub mod list;
pub mod quality;
mod scope;
pub mod settings;
mod store;
mod swap;
mod zip;

#[cfg(test)]
pub(crate) mod testing;

#[cfg(test)]
thread_local!(static PRETEND_RUNNING: std::cell::Cell<bool> = const { std::cell::Cell::new(false) });

fn game_running() -> bool {
    #[cfg(test)]
    if PRETEND_RUNNING.get() {
        return true;
    }
    crate::platform::game_running()
}

/// Refuses what the running game would undo or see half done.
fn idle() -> Result<()> {
    if game_running() { Err(Error::new("players.game_running")) } else { Ok(()) }
}

/// An ini file for reading only: empty when it is not there, and a stray byte that is no UTF-8 loses nothing but itself.
fn read_ini(path: &Path) -> Ini {
    std::fs::read(path).map(|b| Ini::parse(&String::from_utf8_lossy(&b))).unwrap_or_else(|_| Ini::empty())
}
