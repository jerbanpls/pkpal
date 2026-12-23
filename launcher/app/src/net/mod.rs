// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
//! Playing together: what the game is told, this PC's addresses, the relay, a Cloud Islands server. Everything here is off or local
//! until the player switches it on; a new connection also changes PRIVACY.md.

pub mod addresses;
pub mod cloud;
pub mod linkplay;
pub mod relay;

/// What the player typed is no address the game can use. Only the window shows it again: it may name somebody's PC.
pub fn bad_address(typed: &str) -> crate::Error {
    crate::Error::new("net.bad_address").with_private("address", typed)
}
