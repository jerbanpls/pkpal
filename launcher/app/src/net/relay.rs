// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
//! The relay on this PC (the crate launcher/relay): from the window, or alone with `--host`.

use crate::{log, net, platform, Error, Result};
use std::sync::Arc;

/// Runs until `stop` or its end with the launcher. Only the player starts it.
pub struct Relay {
    server: pokopia_relay::RelayServer,
}

impl Relay {
    pub fn start(port: u16, password: &str) -> Result<Relay> {
        if password.len() > 255 {
            return Err(Error::new("net.bad_password"));
        }
        let cfg = pokopia_relay::Config { password: password.into(), log: Some(Arc::new(|line: &str| log::line("relay", line))), ..Default::default() };
        let server = pokopia_relay::RelayServer::start(("0.0.0.0", port), cfg, 0)
            .map_err(|e| Error::new("net.cannot_listen").with("port", port).detail(e))?;
        log::line("relay", &format!("listens on port {port}"));
        Ok(Relay { server })
    }

    pub fn players(&self) -> usize {
        self.server.status().clients
    }

    pub fn stop(mut self) {
        self.server.stop();
    }
}

/// `--host`: until Ctrl+C (`platform::catch_interrupt`), log lines on stdout. `args`: the relay's own options
/// (`pokopia_relay::cli::parse`). Returns the exit code: 0, 1 cannot listen, 2 wrong options.
pub fn run_here(args: &[String]) -> i32 {
    let mut options = match pokopia_relay::cli::parse(args) {
        Ok(options) => options,
        Err(e) => {
            eprintln!("{e}");
            return 2;
        }
    };
    for warning in &options.warnings {
        eprintln!("{warning}");
    }
    if !options.quiet {
        options.cfg.log = Some(Arc::new(|line: &str| println!("{line}")));
    }
    platform::catch_interrupt();
    let server = match pokopia_relay::RelayServer::start(options.addr, options.cfg, options.stats_s) {
        Ok(server) => server,
        Err(e) => {
            eprintln!("{}", Error::new("net.cannot_listen").with("port", options.addr.port()).detail(e).log_line());
            return 1;
        }
    };
    for line in pokopia_relay::cli::banner(server.local_addr()) {
        println!("{line}");
    }
    if let Ok(found) = net::addresses::read() {
        for a in found.home.iter().chain(&found.overlay) {
            println!("For visitors: {}:{} ({})", a.ip, server.local_addr().port(), a.via);
        }
    }
    while !platform::interrupted() {
        std::thread::sleep(std::time::Duration::from_millis(200));
    }
    drop(server);
    0
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_relay_listens_and_stops_and_a_taken_port_is_told() {
        let taken = std::net::TcpListener::bind("0.0.0.0:0").unwrap();
        let port = taken.local_addr().unwrap().port();
        assert_eq!(Relay::start(port, "").err().map(|e| e.key), Some("net.cannot_listen"));
        drop(taken);
        // another test starting a program may hold the closed socket for a moment
        let free = || (0..100).find_map(|_| Relay::start(port, "secret").map_err(|_| std::thread::sleep(std::time::Duration::from_millis(20))).ok());
        let relay = free().unwrap();
        assert_eq!(relay.players(), 0);
        relay.stop();
        assert!(free().is_some());
        assert_eq!(run_here(&["--port".into(), "x".into()]), 2);
    }
}
