// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
//! The player's game files: find them, look at them, unpack them. Nothing here changes a file the player gave us.


// the format readers hand out lists of files as tuples
#![allow(clippy::type_complexity)]

pub mod dump;
mod nup;
mod nx;
pub(crate) mod package;
pub mod scan;
pub mod unpack;
pub mod writecheck;
