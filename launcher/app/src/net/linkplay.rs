// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
// The meaning of the keys, older forms included, follows Recompia's Link Play page (GPL-3.0-or-later).
//! Link Play: `[net]` in pkp.ini, through players/settings.rs. runtime/docs/CONFIG.md is the contract.

use crate::players::settings::{self, File, Key};
use crate::{Error, Result};
use std::net::Ipv4Addr;
use std::path::Path;

/// The port a host without a relay listens on.
pub const HOST_PORT: u16 = 39660;
/// The port of a relay.
pub const RELAY_PORT: u16 = pokopia_relay::DEFAULT_PORT;
/// `[net] server` of a player who hosts without a relay.
pub const NO_RELAY: &str = "auto";
/// Where a host of an older version listened.
const OLD_HOST_PORT: u16 = 47600;
/// The old project's public relay: written by its launcher, not typed by the player.
const RETIRED_RELAY: Ipv4Addr = Ipv4Addr::new(204, 216, 111, 91);

#[derive(Clone, Debug, Default, PartialEq)]
pub enum LinkPlay {
    #[default]
    Off,
    /// Needs no address.
    HomeNetwork,
    /// Through a relay one of the players runs. `relay`: an IPv4 address with a port (`HOST_PORT`: straight to a host), or `NO_RELAY`.
    Internet { relay: String, password: String },
}

/// `IPv4[:port]` as the game takes it, with `port` when none is written. None: no address a PC can have.
pub fn address(text: &str, port: u16) -> Option<String> {
    let text = text.trim();
    let (ip, port) = match text.split_once(':') {
        Some((ip, given)) => (ip, given.parse().ok().filter(|p| *p > 0)?),
        None => (text, port),
    };
    let ip: Ipv4Addr = ip.parse().ok()?;
    (ip.octets()[0] != 0 && ip.octets()[0] < 224).then(|| format!("{ip}:{port}"))
}

/// A relay's password must be one that every player can enter: the relay on this PC asks for the same.
pub fn check_password(text: &str) -> Result<()> {
    if text.len() > 255 || text.contains(['\n', '\r', ';', '#']) {
        return Err(Error::new("net.bad_password"));
    }
    Ok(())
}

/// What an older version's internet keys mean now.
fn older(mode: &str, relay: &str) -> Option<String> {
    if !relay.is_empty() {
        return address(relay, RELAY_PORT).filter(|a| !a.starts_with(&format!("{RETIRED_RELAY}:")));
    }
    if let Some(host) = mode.strip_prefix("join:") {
        let address = address(host, HOST_PORT)?;
        return Some(match address.strip_suffix(&format!(":{OLD_HOST_PORT}")) {
            Some(ip) => format!("{ip}:{HOST_PORT}"),
            None => address,
        });
    }
    (mode == "auto" || mode.starts_with("auto:")).then(|| NO_RELAY.into())
}

/// The keys as the game reads them. `get`: a key of `[net]`.
fn interpret(get: &dyn Fn(&'static str) -> Option<String>) -> LinkPlay {
    let word = |key| get(key).map(|v| v.trim().to_ascii_lowercase());
    let mode = word("mode").unwrap_or_else(|| "auto".into());
    let password = get("password").unwrap_or_default().trim().to_string();
    if matches!(mode.as_str(), "" | "off" | "0") {
        return LinkPlay::Off;
    }
    let protocol = word("protocol").unwrap_or_default();
    if protocol == "linkplay" {
        let relay = get("server").map(|s| s.trim().to_string()).filter(|s| !s.is_empty()).unwrap_or_else(|| NO_RELAY.into());
        return LinkPlay::Internet { relay, password };
    }
    let internet = word("internet").is_some_and(|v| matches!(v.as_str(), "1" | "true" | "yes" | "on"));
    if matches!(protocol.as_str(), "" | "native") && internet {
        if let Some(relay) = older(&mode, get("relay").unwrap_or_default().trim()) {
            return LinkPlay::Internet { relay, password };
        }
    }
    LinkPlay::HomeNetwork
}

/// The lines to write; None removes one. Keys of older versions that are still set are cleared, never added.
fn edits(get: &dyn Fn(&'static str) -> Option<String>, choice: &LinkPlay) -> Result<Vec<(&'static str, Option<String>)>> {
    let mut edits: Vec<(&'static str, Option<String>)> = match choice {
        LinkPlay::Off => return Ok(vec![("mode", Some("off".into()))]),
        LinkPlay::HomeNetwork => vec![("protocol", Some("lan".into())), ("mode", Some("auto".into()))],
        LinkPlay::Internet { relay, password } => {
            let server = if relay == NO_RELAY {
                NO_RELAY.into()
            } else {
                address(relay, RELAY_PORT).ok_or_else(|| super::bad_address(relay))?
            };
            check_password(password)?;
            let password = Some(password.clone()).filter(|p| !p.is_empty());
            vec![("protocol", Some("linkplay".into())), ("server", Some(server)), ("password", password), ("mode", Some("auto".into()))]
        }
    };
    for (key, cleared) in [("internet", "false"), ("relay", ""), ("room_code", "")] {
        if get(key).is_some_and(|v| !v.trim().is_empty() && !v.trim().eq_ignore_ascii_case(cleared)) {
            edits.push((key, Some(cleared.into())));
        }
    }
    Ok(edits)
}

fn key(name: &'static str) -> Key {
    Key(File::Game, "net", name)
}

/// Each key read once; the first failure is the answer.
fn values(game_dir: &Path) -> Result<Vec<(&'static str, Option<String>)>> {
    ["mode", "protocol", "server", "password", "internet", "relay", "room_code"].into_iter().map(|name| Ok((name, settings::get(game_dir, key(name))?))).collect()
}

fn of<'a>(values: &'a [(&'static str, Option<String>)]) -> impl Fn(&'static str) -> Option<String> + 'a {
    |name| values.iter().find(|(k, _)| *k == name).and_then(|(_, v)| v.clone())
}

pub fn read(game_dir: &Path) -> Result<LinkPlay> {
    Ok(interpret(&of(&values(game_dir)?)))
}

/// Err when the address is none; nothing is written then.
pub fn write(game_dir: &Path, choice: &LinkPlay) -> Result<()> {
    let values = values(game_dir)?;
    let edits = edits(&of(&values), choice)?;
    let lines: Vec<(Key, Option<&str>)> = edits.iter().map(|(name, value)| (key(name), value.as_deref())).collect();
    settings::set(game_dir, &lines)
}

#[cfg(test)]
mod tests {
    use super::*;

    fn map(text: &str) -> impl Fn(&'static str) -> Option<String> + '_ {
        |name| text.split(';').find_map(|line| line.split_once('=').filter(|(k, _)| *k == name).map(|(_, v)| v.to_string()))
    }

    fn internet(relay: &str) -> LinkPlay {
        LinkPlay::Internet { relay: relay.into(), password: String::new() }
    }

    #[test]
    fn a_file_means_what_the_game_makes_of_it() {
        for (file, meaning) in [
            ("", LinkPlay::HomeNetwork),
            ("mode=off;protocol=linkplay", LinkPlay::Off),
            ("mode=", LinkPlay::Off),
            ("protocol=lan;mode=auto", LinkPlay::HomeNetwork),
            ("protocol=linkplay", internet("auto")),
            ("protocol=linkplay;server=192.0.2.10:47610", internet("192.0.2.10:47610")),
            ("internet=true;relay=192.0.2.10", internet("192.0.2.10:47610")),
            ("internet=true;relay=204.216.111.91:47610", LinkPlay::HomeNetwork),
            ("internet=true;mode=join:192.0.2.9:47600", internet("192.0.2.9:39660")),
            ("internet=true;mode=auto", internet("auto")),
            ("mode=join:192.0.2.9", LinkPlay::HomeNetwork),
        ] {
            assert_eq!(interpret(&map(file)), meaning, "{file}");
        }
    }

    #[test]
    fn writing_clears_only_the_old_keys_that_are_there() {
        let lines = edits(&map("internet=true;relay="), &internet("192.0.2.10")).unwrap();
        let text: Vec<String> = lines.iter().map(|(k, v)| format!("{k}={}", v.as_deref().unwrap_or("(removed)"))).collect();
        assert_eq!(text, ["protocol=linkplay", "server=192.0.2.10:47610", "password=(removed)", "mode=auto", "internet=false"]);
        assert_eq!(edits(&map(""), &LinkPlay::Off).unwrap(), [("mode", Some("off".to_string()))]);
    }

    #[test]
    fn what_is_no_address_is_not_written() {
        for bad in ["", "here", "0.1.2.3", "224.0.0.1", "192.0.2.1:0", "192.0.2.1:70000", "192.0.2.256"] {
            assert!(edits(&map(""), &internet(bad)).is_err(), "{bad}");
        }
        assert_eq!(address(" 192.0.2.1 ", 5).unwrap(), "192.0.2.1:5");
    }
}
