// SPDX-License-Identifier: GPL-3.0-or-later
//! Standalone UDP relay binary for `nxrt::world_link` (co-op v3).

use std::net::UdpSocket;
use std::sync::atomic::AtomicBool;
use std::sync::Arc;
use std::time::Duration;

use recompia_world_relay::{serve_socket, Config, DEFAULT_PORT};

fn main() {
    let mut cfg = Config::default();
    let args: Vec<String> = std::env::args().skip(1).collect();
    let mut i = 0;
    while i < args.len() {
        match args[i].as_str() {
            "--help" | "-h" => {
                println!(
                    "recompia-world-relay {}\n\
                     Usage: recompia-world-relay [--listen ADDR:PORT] [--max-servers N] [--max-clients N]\n\
                                                 [--server-timeout S] [--client-timeout S] [--quiet]\n\
                     Default listen: 0.0.0.0:{DEFAULT_PORT}",
                    env!("CARGO_PKG_VERSION")
                );
                return;
            }
            "--version" => {
                println!("recompia-world-relay {}", env!("CARGO_PKG_VERSION"));
                return;
            }
            "--listen" if i + 1 < args.len() => {
                i += 1;
                cfg.listen = args[i].clone();
            }
            "--max-servers" if i + 1 < args.len() => {
                i += 1;
                cfg.max_servers = args[i].parse().expect("invalid --max-servers");
            }
            "--max-clients" if i + 1 < args.len() => {
                i += 1;
                cfg.max_clients_per_server = args[i].parse().expect("invalid --max-clients");
            }
            "--server-timeout" if i + 1 < args.len() => {
                i += 1;
                cfg.server_timeout = Duration::from_secs(args[i].parse().expect("invalid --server-timeout"));
            }
            "--client-timeout" if i + 1 < args.len() => {
                i += 1;
                cfg.client_timeout = Duration::from_secs(args[i].parse().expect("invalid --client-timeout"));
            }
            "--quiet" => cfg.quiet = true,
            other => {
                eprintln!("unknown argument: {other}");
                std::process::exit(2);
            }
        }
        i += 1;
    }

    let sock = UdpSocket::bind(&cfg.listen).unwrap_or_else(|e| {
        eprintln!("cannot bind UDP {}: {e}", cfg.listen);
        std::process::exit(1);
    });
    if !cfg.quiet {
        eprintln!(
            "[world-relay] listening on UDP {} (max {} servers, {} clients/server)",
            sock.local_addr().unwrap(),
            cfg.max_servers,
            cfg.max_clients_per_server
        );
    }
    let stop = Arc::new(AtomicBool::new(false));
    if let Err(e) = serve_socket(sock, cfg, stop) {
        eprintln!("[world-relay] fatal: {e}");
        std::process::exit(1);
    }
}
