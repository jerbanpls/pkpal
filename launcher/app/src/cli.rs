// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
//! The command line. The spelling is that of the earlier test builds (docs/command-line.md): RecompLauncher, shortcuts and scripts use
//! it. `parse` only reads; `run` does.

use crate::config::Config;
use crate::{build, console, i18n, net, paths, play, Error, Result};
use std::path::PathBuf;

#[derive(Debug, Default, PartialEq)]
pub struct Install {
    /// `--game`: the game folder for this start only.
    pub game: Option<PathBuf>,
    /// `--dump=`: a .nup or .nx package or a folder of game files; remembered.
    pub dump: Option<PathBuf>,
    /// `--dlc=`: an add-on as .nsp.
    pub dlc: Option<PathBuf>,
    /// `--profile`: by name in any case, or by id.
    pub profile: Option<String>,
}

#[derive(Debug, PartialEq)]
pub enum Mode {
    /// `profile`: chosen in the window from the start.
    Window { profile: Option<String> },
    Play(Install),
    SetUp(Install),
    /// The relay's own options, for its own parser.
    Host(Vec<String>),
    Help,
    Version,
}

const PLAY: &str = "pkpal --play [--game <folder>] [--profile <name>]";
const SET_UP: &str = "pkpal --set-up [--game <folder>] [--dump=<.nup or .nx file, or folder>]";

fn help() -> String {
    format!(
        "PKPal {}\n\n{}\n\n  pkpal [--profile <name>]\n  {PLAY}\n  {SET_UP}\n  pkpal --host {}\n  pkpal --help\n  pkpal --version\n\n{}",
        env!("CARGO_PKG_VERSION"),
        i18n::t("cli.help"),
        pokopia_relay::cli::OPTIONS,
        paths::PROJECT
    )
}

/// Err: a sentence for the terminal; exit code 2.
pub fn parse(args: &[String]) -> std::result::Result<Mode, String> {
    let is_mode = |a: &&String| matches!(a.as_str(), "--host" | "--set-up" | "--play" | "--help" | "-h" | "--version");
    let mode = args.iter().find(is_mode).map(String::as_str);
    let rest = || args.iter().filter(|a| Some(a.as_str()) != mode).map(String::as_str);
    Ok(match mode {
        None => Mode::Window { profile: options(rest(), &["--profile"], true)?.profile },
        Some("--play") => Mode::Play(options(rest(), &["--game", "--profile"], false)?),
        Some("--set-up") => Mode::SetUp(options(rest(), &["--game", "--dump", "--dlc"], false)?),
        Some("--host") => Mode::Host(rest().map(String::from).collect()),
        Some("--version") => Mode::Version,
        Some(_) => Mode::Help,
    })
}

/// `--name value` and `--name=value`, but `--dump=` and `--dlc=` only in the second form, as ever. `lenient`: other arguments are
/// passed over; the window must open for whatever a desktop or an older shortcut adds.
fn options<'a>(mut args: impl Iterator<Item = &'a str>, allowed: &[&str], lenient: bool) -> std::result::Result<Install, String> {
    let mut found = Install::default();
    while let Some(arg) = args.next() {
        let (name, joined) = arg.split_once('=').map_or((arg, None), |(name, value)| (name, Some(value)));
        let only_joined = matches!(name, "--dump" | "--dlc");
        if !allowed.contains(&name) || (only_joined && joined.is_none()) {
            if lenient {
                continue;
            }
            return Err(format!("Unknown option: {arg}"));
        }
        let value = joined.or_else(|| args.next()).filter(|v| !v.trim().is_empty() && (joined.is_some() || !v.starts_with("--")));
        let value = value.ok_or_else(|| format!("{name} needs a value."))?;
        let twice = match name {
            "--game" => found.game.replace(value.into()).is_some(),
            "--dump" => found.dump.replace(value.into()).is_some(),
            "--dlc" => found.dlc.replace(value.into()).is_some(),
            _ => found.profile.replace(value.into()).is_some(),
        };
        if twice {
            return Err(format!("Use {name} only once."));
        }
    }
    Ok(found)
}

/// Every mode but the window, to its end; returns the exit code. `trouble`: the settings file did not read.
pub fn run(mode: std::result::Result<Mode, String>, cfg: Config, trouble: Option<Error>) -> i32 {
    crate::care::update::finish_interrupted();
    let needs_settings = matches!(mode, Ok(Mode::Play(_) | Mode::SetUp(_)));
    if let Some(e) = trouble.filter(|_| needs_settings) {
        return failed(&e); // the defaults would name another game folder
    }
    match mode {
        Err(wrong) => {
            eprintln!("{wrong}\n\n{}", help());
            2
        }
        Ok(Mode::Help) => {
            println!("{}", help());
            0
        }
        Ok(Mode::Version) => {
            println!("PKPal {}", env!("CARGO_PKG_VERSION"));
            0
        }
        Ok(Mode::Host(args)) => net::relay::run_here(&args),
        Ok(Mode::SetUp(install)) => match game_dir(&install, &cfg) {
            Ok(game_dir) => {
                let request = build::setup::Request { game_dir, source: install.dump, add_on: install.dlc, cfg, early: false };
                console::run("tab.setup", |job| build::setup::run(job, &request))
            }
            Err(e) => failed(&e),
        },
        Ok(Mode::Play(install)) => play_here(&install, &cfg).unwrap_or_else(|e| failed(&e)),
        Ok(Mode::Window { .. }) => 2, // lib.rs opens it
    }
}

fn failed(e: &Error) -> i32 {
    crate::log::line("cli", &e.log_line());
    eprintln!("{}", e.text());
    1
}

fn game_dir(install: &Install, cfg: &Config) -> Result<PathBuf> {
    let dir = install.game.clone().unwrap_or_else(|| paths::game_dir(cfg));
    std::path::absolute(&dir).map_err(|e| Error::new("error.no_folder").with("folder", dir.display()).detail(e))
}

/// The game, then what follows it. Returns the game's exit code.
fn play_here(install: &Install, cfg: &Config) -> Result<i32> {
    let game_dir = game_dir(install, cfg)?;
    println!("{}", i18n::t("play.starting"));
    let request = play::start::Request { game_dir: game_dir.clone(), cfg: cfg.clone(), profile: install.profile.clone() };
    let exit = play::start::start(&request, &|| Ok(()), Box::new(|| ()))?.wait();
    println!("{}", exit.text());
    console::run("play.after", |job| play::start::after(job, &game_dir, &exit));
    Ok(exit.code.unwrap_or(1))
}

#[cfg(test)]
mod tests {
    use super::*;

    fn read(args: &[&str]) -> std::result::Result<Mode, String> {
        parse(&args.iter().map(|a| a.to_string()).collect::<Vec<_>>())
    }

    #[test]
    fn help_points_to_something_a_player_has() {
        let help = help();
        assert!(help.contains("https://github.com/jerbanpls/pkpal"), "{help}");
        assert!(!help.contains("docs/"), "the package has no docs folder: {help}");
    }

    #[test]
    fn the_spelling_of_the_earlier_builds_is_kept() {
        let setup = Install { game: Some("my game".into()), dump: Some("a=b.nx".into()), dlc: Some("x y.nsp".into()), profile: None };
        assert_eq!(read(&["--set-up", "--dlc=x y.nsp", "--game", "my game", "--dump=a=b.nx"]), Ok(Mode::SetUp(setup)));
        let play = Install { profile: Some("Mary Jane".into()), ..Install::default() };
        assert_eq!(read(&["--play", "--profile", "Mary Jane"]), read(&["--profile=Mary Jane", "--play"]));
        assert_eq!(read(&["--play", "--profile", "Mary Jane"]), Ok(Mode::Play(play)));
        assert_eq!(read(&["--host", "--port", "5"]), Ok(Mode::Host(vec!["--port".into(), "5".into()])));
        assert_eq!((read(&["-h"]), read(&["--version"])), (Ok(Mode::Help), Ok(Mode::Version)));
    }

    #[test]
    fn the_window_opens_whatever_else_is_given() {
        assert_eq!(read(&[]), Ok(Mode::Window { profile: None }));
        assert_eq!(read(&["--updated", "--profile", "p1"]), Ok(Mode::Window { profile: Some("p1".into()) }));
    }

    #[test]
    fn wrong_options_are_refused() {
        for args in [
            &["--set-up", "--game"][..], &["--set-up", "--game", "--dlc=x"], &["--set-up", "--dump="], &["--set-up", "--dump", "x"],
            &["--set-up", "--profile", "a"], &["--set-up", "--dump=x", "--dump=y"], &["--play", "--dump=x"], &["--play", "--profile", " "],
            &["--play", "--set-up"], &["--profile"],
        ] {
            assert!(read(args).is_err(), "{args:?}");
        }
    }
}
