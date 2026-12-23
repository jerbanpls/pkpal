// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
//! The relay's command line (the launcher's `--host` and the standalone `pokopia-relay`): one parser, so both take the same options.

use crate::Config;
use std::net::{Ipv4Addr, SocketAddrV4};

pub const OPTIONS: &str = "[--listen <IPv4>[:<port>]] [--port N] [--password TEXT] [--no-udp] [--rooms N] [--links N] [--per-ip N] [--stats S] [--quiet]";

/// What the command line asked for. `stats_s`: a counters line every so many seconds (0: never). `quiet`: no log lines.
pub struct Args {
    pub addr: SocketAddrV4,
    pub cfg: Config,
    pub stats_s: u64,
    pub quiet: bool,
    /// Options this relay does not have, to print: an older service file still starts it.
    pub warnings: Vec<String>,
}

/// Parses `args` (no program name; a leading `--host` is skipped). Err: a known option with a value it cannot take.
pub fn parse(args: &[String]) -> Result<Args, String> {
    let mut a = Args {
        addr: SocketAddrV4::new(Ipv4Addr::UNSPECIFIED, crate::DEFAULT_PORT),
        cfg: Config::default(),
        stats_s: 60,
        quiet: false,
        warnings: Vec::new(),
    };
    let mut it = args.iter().peekable();
    while let Some(name) = it.next() {
        let mut value = || it.next().ok_or_else(|| format!("{} needs a value. Options: {}", name, OPTIONS));
        match name.as_str() {
            "--host" => {}
            "--no-udp" => a.cfg.udp = false,
            "--quiet" => a.quiet = true,
            "--listen" => a.addr = listen(value()?, a.addr.port())?,
            "--password" => a.cfg.password = password(value()?)?,
            "--port" => a.addr.set_port(number(name, value()?)?),
            "--rooms" => a.cfg.max_rooms = number(name, value()?)?,
            "--links" => a.cfg.max_clients = number(name, value()?)?,
            "--per-ip" => a.cfg.max_per_ip = number(name, value()?)?,
            "--stats" => a.stats_s = number(name, value()?)?,
            _ => {
                a.warnings.push(format!("{} is not an option of this relay: ignored", name));
                it.next_if(|v| !v.starts_with("--")); // its value
            }
        }
    }
    Ok(a)
}

fn number<T: std::str::FromStr>(name: &str, v: &str) -> Result<T, String> {
    v.parse().map_err(|_| format!("{} {}: a number is wanted there", name, v))
}

fn password(v: &str) -> Result<String, String> {
    if v.len() > 255 {
        return Err("--password: at most 255 bytes".into());
    }
    Ok(v.to_string())
}

fn listen(v: &str, port: u16) -> Result<SocketAddrV4, String> {
    v.parse().or_else(|_| v.parse().map(|ip| SocketAddrV4::new(ip, port))).map_err(|_| format!("--listen {}: <IPv4>[:<port>] wanted", v))
}

/// The lines every relay prints once it listens.
pub fn banner(addr: std::net::SocketAddr) -> [String; 2] {
    [
        format!("Link Play relay running on {}.", addr),
        "Anyone who can reach this address can open rooms here. Game traffic is not encrypted: whoever runs the relay can read it.".to_string(),
    ]
}

#[cfg(test)]
mod tests {
    use super::*;

    fn run(line: &str) -> Result<Args, String> {
        parse(&line.split_whitespace().map(String::from).collect::<Vec<_>>())
    }

    #[test]
    fn options_set_what_they_say() {
        let a = run("--host --port 5000 --listen 127.0.0.1 --rooms 500 --links 4000 --per-ip 8 --stats 300 --no-udp --quiet --password x").unwrap();
        assert_eq!(a.addr, "127.0.0.1:5000".parse().unwrap());
        assert_eq!((a.cfg.max_rooms, a.cfg.max_clients, a.cfg.max_per_ip, a.stats_s), (500, 4000, 8, 300));
        assert!(!a.cfg.udp && a.quiet && a.cfg.password == "x" && a.warnings.is_empty());
        assert_eq!(run("--listen 192.0.2.1:7").unwrap().addr, "192.0.2.1:7".parse().unwrap());
        assert_eq!(run("").unwrap().addr.port(), 47610);
        assert!(run("--port 99999").is_err() && run("--rooms").is_err() && run("--listen here").is_err());
    }

    #[test]
    fn an_old_service_file_still_starts_the_relay() {
        let a = run("--rooms 500 --no-invites --room-hours 12 --invites 4096 --links 4000").unwrap();
        assert_eq!((a.cfg.max_rooms, a.cfg.max_clients, a.warnings.len()), (500, 4000, 3));
    }
}
