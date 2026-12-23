// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
//! PKPal in the system's application menu. What each system needs for it belongs in platform/.

use super::icon::png;
use crate::config::Icon;
use crate::{fsutil, paths, platform, Explain, Result};

/// None: this system needs no entry (macOS), the button is not shown.
pub fn present() -> Result<Option<bool>> {
    Ok(platform::menu_entry_path().map(|file| file.is_file()))
}

pub fn add(icon: Icon) -> Result<()> {
    let Some(file) = platform::menu_entry_path() else { return Ok(()) };
    let picture = paths::data_dir().join("icon.png");
    fsutil::write_atomic(&picture, png(icon)).or_error("care.menu.failed")?;
    platform::write_menu_entry(&file, &paths::program(), &picture).or_error("care.menu.failed")
}

pub fn remove() -> Result<()> {
    let Some(file) = platform::menu_entry_path() else { return Ok(()) };
    match std::fs::remove_file(file) {
        Err(e) if e.kind() != std::io::ErrorKind::NotFound => Err(e).or_error("care.menu.failed"),
        _ => Ok(()),
    }
}
