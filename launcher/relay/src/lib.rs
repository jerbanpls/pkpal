// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
//! The Link Play relay for internet play: players connect to it, open or find a room, and it carries the room's game datagrams between
//! them. RELAY_PROTOCOL.md is the protocol (version 4) with its limits; the relay inside a hosting game (runtime/src/net/relay_server.cpp) speaks
//! the same one. The launcher runs it on a thread, `pokopia-relay` is the same thing as a program for a server.

mod auth;
pub mod cli;
mod hub;
pub mod random;
mod server;
mod wire;

pub use hub::Stats;
pub use server::{RelayServer, Status};
use std::sync::Arc;

/// TCP and UDP. The relay inside a hosting game listens on 39660.
pub const DEFAULT_PORT: u16 = 47610;

pub type Log = Arc<dyn Fn(&str) + Send + Sync>;

#[derive(Clone)]
pub struct Config {
    /// Offer the UDP path for game datagrams.
    pub udp: bool,
    /// What a player's game must send to connect. Empty: anyone may.
    pub password: String,
    pub max_rooms: usize,
    /// Connections in all, and from one IPv4 address.
    pub max_clients: usize,
    pub max_per_ip: usize,
    /// Where log lines go (None: nowhere). Never a player's name, a password, a room code or anything of the game.
    pub log: Option<Log>,
}

impl Default for Config {
    fn default() -> Config {
        Config { udp: true, password: String::new(), max_rooms: 64, max_clients: 256, max_per_ip: 24, log: None }
    }
}

#[cfg(test)]
mod tests;
