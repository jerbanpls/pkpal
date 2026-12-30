// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
//! PKPal's icons, one of which the player chooses. They are made by tools/art/draw_icons.py, the P
//! of the PKPal logo by draw_logo.py. What a package holds (the program's own
//! icon on macOS, the system's menu entry on NixOS) is always the leaf.

use super::{menu, steam};
use crate::config::Icon;
use crate::Result;

/// 256x256.
pub fn png(icon: Icon) -> &'static [u8] {
    match icon {
        Icon::Leaf => include_bytes!("../../assets/icons/leaf-256.png"),
        Icon::Flower => include_bytes!("../../assets/icons/flower-256.png"),
        Icon::Bouquet => include_bytes!("../../assets/icons/bouquet-256.png"),
        Icon::Pal => include_bytes!("../../assets/icons/pal-256.png"),
    }
}

/// Another icon was chosen: PKPal's entries in the application menu and in Steam get it, where the player has added them. It reads and
/// writes files, so never while a page is drawn.
pub fn follow(icon: Icon) -> Result<()> {
    if menu::present()? == Some(true) {
        menu::add(icon)?;
    }
    steam::change_icon(icon)
}
