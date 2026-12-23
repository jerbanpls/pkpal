// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
//! PKPal's launcher. Wiring only: a command line mode, or the window. The module map is in ARCHITECTURE.md.

pub mod cli;
pub mod config;
pub mod console;
pub mod error;
pub mod fsutil;
pub mod i18n;
pub mod ini;
pub mod jobs;
pub mod log;
pub mod paths;
pub mod platform;
pub mod timefmt;

pub mod build;
pub mod care;
pub mod files;
pub mod net;
pub mod play;
pub mod players;
pub mod ui;

pub use error::{Error, Explain, Result};

/// The whole program; returns its exit code. `args` without the program's name.
pub fn run(args: &[String]) -> i32 {
    log::start(&paths::log_dir());
    let (cfg, trouble) = config::load_or_default();
    i18n::set(&cfg.language);
    match cli::parse(args) {
        Ok(cli::Mode::Window { profile }) => ui::open(cfg, trouble, profile),
        mode => {
            platform::attach_console();
            cli::run(mode, cfg, trouble)
        }
    }
}

#[cfg(test)]
mod tests;
