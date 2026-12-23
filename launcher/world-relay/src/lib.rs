// SPDX-License-Identifier: GPL-3.0-or-later
//! Dumb UDP forwarder relay for `nxrt::world_link` (T1-TRANSPORT.md section 2.2).
//!
//! Wire layout (little-endian):
//! - Control packets (`"NXWR"`, version 1):
//!     [0..4]  "NXWR"
//!     [4]     version = 1
//!     [5]     kind:
//!               1 = REGISTER (server -> relay): u8 id_len + id (1..32 ASCII [A-Za-z0-9_-]) + [u8; 16] secret
//!               2 = REGISTERED (relay -> server): u8 status (0=ok, 1=id_in_use, 2=limit_reached, 3=bad_id)
//!               3 = ROUTE (client -> relay): u64 token + u8 id_len + id
//! - World-link datagrams (`"NXWL"`, 16..=1200 bytes):
//!     [0..4]  "NXWL"
//!     [8..16] u64 LE random connection token (non-zero)
//!   Forwarded unchanged between the client that registered `token` via ROUTE and the server registered under `id`.

use std::collections::HashMap;
use std::io;
use std::net::{SocketAddr, UdpSocket};
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::Arc;
use std::time::{Duration, Instant};

pub const DEFAULT_PORT: u16 = 47621;
pub const MAX_PACKET: usize = 1200;
pub const MIN_WORLD_LINK_PACKET: usize = 16;

pub const MAGIC_RELAY: &[u8; 4] = b"NXWR";
pub const MAGIC_WORLD_LINK: &[u8; 4] = b"NXWL";
pub const RELAY_VERSION: u8 = 1;

pub const KIND_REGISTER: u8 = 1;
pub const KIND_REGISTERED: u8 = 2;
pub const KIND_ROUTE: u8 = 3;

pub const STATUS_OK: u8 = 0;
pub const STATUS_ID_IN_USE: u8 = 1;
pub const STATUS_LIMIT_REACHED: u8 = 2;
pub const STATUS_BAD_ID: u8 = 3;

#[derive(Clone, Debug)]
pub struct Config {
    pub listen: String,
    pub max_servers: usize,
    pub max_clients_per_server: usize,
    pub server_timeout: Duration,
    pub takeover_after: Duration,
    pub client_timeout: Duration,
    pub max_packets_per_sec_per_token: u32,
    pub quiet: bool,
}

impl Default for Config {
    fn default() -> Self {
        Self {
            listen: format!("0.0.0.0:{DEFAULT_PORT}"),
            max_servers: 256,
            max_clients_per_server: 4,
            server_timeout: Duration::from_secs(20),
            takeover_after: Duration::from_secs(7),
            client_timeout: Duration::from_secs(30),
            max_packets_per_sec_per_token: 8000,
            quiet: false,
        }
    }
}

pub fn valid_server_id(id: &str) -> bool {
    !id.is_empty()
        && id.len() <= 32
        && id
            .bytes()
            .all(|b| b.is_ascii_alphanumeric() || b == b'-' || b == b'_')
}

pub fn encode_register(id: &str, secret: &[u8; 16]) -> Vec<u8> {
    let mut out = Vec::with_capacity(6 + 1 + id.len() + 16);
    out.extend_from_slice(MAGIC_RELAY);
    out.push(RELAY_VERSION);
    out.push(KIND_REGISTER);
    out.push(id.len() as u8);
    out.extend_from_slice(id.as_bytes());
    out.extend_from_slice(secret);
    out
}

pub fn encode_registered(status: u8) -> [u8; 7] {
    [
        MAGIC_RELAY[0],
        MAGIC_RELAY[1],
        MAGIC_RELAY[2],
        MAGIC_RELAY[3],
        RELAY_VERSION,
        KIND_REGISTERED,
        status,
    ]
}

pub fn encode_route(token: u64, id: &str) -> Vec<u8> {
    let mut out = Vec::with_capacity(6 + 8 + 1 + id.len());
    out.extend_from_slice(MAGIC_RELAY);
    out.push(RELAY_VERSION);
    out.push(KIND_ROUTE);
    out.extend_from_slice(&token.to_le_bytes());
    out.push(id.len() as u8);
    out.extend_from_slice(id.as_bytes());
    out
}

struct ServerEntry {
    addr: SocketAddr,
    secret: [u8; 16],
    last_seen: Instant,
}

struct ClientRoute {
    client_addr: SocketAddr,
    server_id: String,
    last_seen: Instant,
    window_start: Instant,
    packets_in_window: u32,
}

#[derive(Default, Debug, Clone)]
pub struct Stats {
    pub servers: usize,
    pub routes: usize,
    pub forwarded_c2s: u64,
    pub forwarded_s2c: u64,
    pub dropped: u64,
}

pub struct Relay {
    cfg: Config,
    servers: HashMap<String, ServerEntry>,
    routes: HashMap<u64, ClientRoute>,
    forwarded_c2s: u64,
    forwarded_s2c: u64,
    dropped: u64,
    dropped_logged: u64,
    last_drop_log: Instant,
}

impl Relay {
    pub fn new(cfg: Config) -> Self {
        Self {
            cfg,
            servers: HashMap::new(),
            routes: HashMap::new(),
            forwarded_c2s: 0,
            forwarded_s2c: 0,
            dropped: 0,
            dropped_logged: 0,
            last_drop_log: Instant::now(),
        }
    }

    pub fn stats(&self) -> Stats {
        Stats {
            servers: self.servers.len(),
            routes: self.routes.len(),
            forwarded_c2s: self.forwarded_c2s,
            forwarded_s2c: self.forwarded_s2c,
            dropped: self.dropped,
        }
    }

    fn log(&self, msg: &str) {
        if !self.cfg.quiet {
            eprintln!("[world-relay] {msg}");
        }
    }

    fn note_drop(&mut self, now: Instant, why: &str) {
        self.dropped += 1;
        if now.duration_since(self.last_drop_log) >= Duration::from_secs(1) {
            let delta = self.dropped - self.dropped_logged;
            self.dropped_logged = self.dropped;
            self.last_drop_log = now;
            self.log(&format!("dropped {delta} packets in the last second (last: {why})"));
        }
    }

    pub fn prune(&mut self, now: Instant) {
        let srv_timeout = self.cfg.server_timeout;
        let mut expired_servers = Vec::new();
        self.servers.retain(|id, s| {
            let keep = now.duration_since(s.last_seen) < srv_timeout;
            if !keep {
                expired_servers.push((id.clone(), s.addr));
            }
            keep
        });
        for (id, addr) in &expired_servers {
            self.log(&format!("forgot server '{id}' ({addr}): idle timeout"));
        }

        let cli_timeout = self.cfg.client_timeout;
        let mut expired_routes = Vec::new();
        self.routes.retain(|token, r| {
            let server_alive = self.servers.contains_key(&r.server_id);
            let keep = server_alive && now.duration_since(r.last_seen) < cli_timeout;
            if !keep {
                expired_routes.push((*token, r.client_addr, r.server_id.clone(), server_alive));
            }
            keep
        });
        for (token, addr, id, server_alive) in expired_routes {
            let why = if server_alive { "idle timeout" } else { "server gone" };
            self.log(&format!("forgot token {token:016x} ({addr} -> '{id}'): {why}"));
        }
    }

    /// Handles one incoming UDP datagram. Returns `Some((destination, bytes_to_send))` when a packet should be sent.
    pub fn handle_packet<'a>(
        &mut self,
        src: SocketAddr,
        buf: &'a [u8],
        now: Instant,
    ) -> Option<(SocketAddr, Vec<u8>)> {
        if buf.len() > MAX_PACKET {
            self.note_drop(now, "oversized datagram");
            return None;
        }
        if buf.len() >= 6 && &buf[0..4] == MAGIC_RELAY {
            if buf[4] != RELAY_VERSION {
                self.note_drop(now, "unknown relay version");
                return None;
            }
            return match buf[5] {
                KIND_REGISTER => self.on_register(src, &buf[6..], now),
                KIND_ROUTE => {
                    self.on_route(src, &buf[6..], now);
                    None
                }
                _ => {
                    self.note_drop(now, "unknown relay control kind");
                    None
                }
            };
        }
        if buf.len() >= MIN_WORLD_LINK_PACKET && &buf[0..4] == MAGIC_WORLD_LINK {
            let token = u64::from_le_bytes(buf[8..16].try_into().ok()?);
            if token == 0 {
                self.note_drop(now, "zero token");
                return None;
            }
            return self.on_world_link(src, token, buf, now);
        }
        self.note_drop(now, "unrecognized datagram");
        None
    }

    fn on_register(&mut self, src: SocketAddr, body: &[u8], now: Instant) -> Option<(SocketAddr, Vec<u8>)> {
        if body.is_empty() {
            self.note_drop(now, "short REGISTER");
            return Some((src, encode_registered(STATUS_BAD_ID).to_vec()));
        }
        let id_len = body[0] as usize;
        if body.len() != 1 + id_len + 16 {
            self.note_drop(now, "malformed REGISTER");
            return Some((src, encode_registered(STATUS_BAD_ID).to_vec()));
        }
        let Ok(id) = std::str::from_utf8(&body[1..1 + id_len]) else {
            return Some((src, encode_registered(STATUS_BAD_ID).to_vec()));
        };
        if !valid_server_id(id) {
            return Some((src, encode_registered(STATUS_BAD_ID).to_vec()));
        }
        let mut secret = [0u8; 16];
        secret.copy_from_slice(&body[1 + id_len..]);

        if let Some(existing) = self.servers.get_mut(id) {
            if existing.secret != secret {
                if now.duration_since(existing.last_seen) < self.cfg.takeover_after {
                    self.log(&format!("rejected REGISTER for '{id}' from {src}: secret mismatch"));
                    return Some((src, encode_registered(STATUS_ID_IN_USE).to_vec()));
                }
                let old_addr = existing.addr;
                existing.addr = src;
                existing.secret = secret;
                existing.last_seen = now;
                self.log(&format!("server '{id}' taken over ({old_addr} -> {src}: missed keep-alive)"));
                return Some((src, encode_registered(STATUS_OK).to_vec()));
            }
            let old_addr = existing.addr;
            existing.addr = src;
            existing.last_seen = now;
            if old_addr != src {
                self.log(&format!("server '{id}' moved NAT addr {old_addr} -> {src}"));
            }
            return Some((src, encode_registered(STATUS_OK).to_vec()));
        }

        if self.servers.len() >= self.cfg.max_servers {
            self.log(&format!("rejected REGISTER for '{id}' from {src}: server limit reached"));
            return Some((src, encode_registered(STATUS_LIMIT_REACHED).to_vec()));
        }
        self.servers.insert(
            id.to_string(),
            ServerEntry {
                addr: src,
                secret,
                last_seen: now,
            },
        );
        self.log(&format!("registered server '{id}' at {src} ({} active)", self.servers.len()));
        Some((src, encode_registered(STATUS_OK).to_vec()))
    }

    fn on_route(&mut self, src: SocketAddr, body: &[u8], now: Instant) {
        if body.len() < 9 {
            self.note_drop(now, "short ROUTE");
            return;
        }
        let token = u64::from_le_bytes(body[0..8].try_into().unwrap());
        if token == 0 {
            self.note_drop(now, "ROUTE zero token");
            return;
        }
        let id_len = body[8] as usize;
        if body.len() != 9 + id_len {
            self.note_drop(now, "malformed ROUTE");
            return;
        }
        let Ok(id) = std::str::from_utf8(&body[9..]) else {
            self.note_drop(now, "non-utf8 ROUTE id");
            return;
        };
        if !self.servers.contains_key(id) {
            self.note_drop(now, "ROUTE for unknown server");
            return;
        }

        if let Some(existing) = self.routes.get_mut(&token) {
            if existing.client_addr == src && existing.server_id == id {
                existing.last_seen = now;
                return;
            }
            self.note_drop(now, "ROUTE token collision");
            return;
        }

        let count_for_server = self.routes.values().filter(|r| r.server_id == id).count();
        if count_for_server >= self.cfg.max_clients_per_server {
            self.log(&format!(
                "rejected ROUTE token {token:016x} from {src} -> '{id}': max {} clients reached",
                self.cfg.max_clients_per_server
            ));
            return;
        }

        self.routes.insert(
            token,
            ClientRoute {
                client_addr: src,
                server_id: id.to_string(),
                last_seen: now,
                window_start: now,
                packets_in_window: 0,
            },
        );
        self.log(&format!("learned token {token:016x} ({src} -> '{id}')"));
    }

    fn on_world_link(
        &mut self,
        src: SocketAddr,
        token: u64,
        buf: &[u8],
        now: Instant,
    ) -> Option<(SocketAddr, Vec<u8>)> {
        let route = match self.routes.get_mut(&token) {
            Some(r) => r,
            None => {
                self.note_drop(now, "unknown token");
                return None;
            }
        };
        let server_addr = match self.servers.get(&route.server_id) {
            Some(s) => s.addr,
            None => {
                self.note_drop(now, "server offline");
                return None;
            }
        };

        if now.duration_since(route.window_start) >= Duration::from_secs(1) {
            route.window_start = now;
            route.packets_in_window = 0;
        }
        route.packets_in_window += 1;
        if route.packets_in_window > self.cfg.max_packets_per_sec_per_token {
            self.note_drop(now, "token rate limit");
            return None;
        }

        if src == route.client_addr {
            route.last_seen = now;
            self.forwarded_c2s += 1;
            Some((server_addr, buf.to_vec()))
        } else if src == server_addr {
            route.last_seen = now;
            self.forwarded_s2c += 1;
            Some((route.client_addr, buf.to_vec()))
        } else {
            self.note_drop(now, "source address mismatch for token");
            None
        }
    }
}

/// Runs the relay loop on `sock` until `stop` becomes true.
pub fn serve_socket(sock: UdpSocket, cfg: Config, stop: Arc<AtomicBool>) -> io::Result<()> {
    sock.set_read_timeout(Some(Duration::from_millis(200)))?;
    let mut relay = Relay::new(cfg);
    let mut buf = [0u8; MAX_PACKET + 1];
    let mut last_prune = Instant::now();
    while !stop.load(Ordering::Relaxed) {
        match sock.recv_from(&mut buf) {
            Ok((n, src)) => {
                let now = Instant::now();
                if let Some((dst, out)) = relay.handle_packet(src, &buf[..n], now) {
                    let _ = sock.send_to(&out, dst);
                }
            }
            Err(e) if e.kind() == io::ErrorKind::WouldBlock || e.kind() == io::ErrorKind::TimedOut => {}
            Err(e) => {
                relay.log(&format!("recv_from error: {e}"));
            }
        }
        let now = Instant::now();
        if now.duration_since(last_prune) >= Duration::from_secs(1) {
            relay.prune(now);
            last_prune = now;
        }
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::net::{IpAddr, Ipv4Addr};

    fn addr(port: u16) -> SocketAddr {
        SocketAddr::new(IpAddr::V4(Ipv4Addr::LOCALHOST), port)
    }

    fn fake_wl_packet(token: u64, payload: &[u8]) -> Vec<u8> {
        let mut p = vec![0u8; 16 + payload.len()];
        p[0..4].copy_from_slice(MAGIC_WORLD_LINK);
        p[4] = 1;
        p[5] = 1; // CONNECT
        p[8..16].copy_from_slice(&token.to_le_bytes());
        p[16..].copy_from_slice(payload);
        p
    }

    #[test]
    fn register_secret_and_bidirectional_forward() {
        let mut r = Relay::new(Config { quiet: true, ..Default::default() });
        let t0 = Instant::now();
        let srv = addr(5000);
        let cli1 = addr(6001);
        let cli2 = addr(6002);
        let secret = [7u8; 16];

        // Server registers
        let (dst, ack) = r.handle_packet(srv, &encode_register("island-1", &secret), t0).unwrap();
        assert_eq!(dst, srv);
        assert_eq!(ack, encode_registered(STATUS_OK));

        // Wrong secret cannot hijack server id while the old server is still sending keep-alives
        let (_, rej) = r.handle_packet(addr(5999), &encode_register("island-1", &[9u8; 16]), t0).unwrap();
        assert_eq!(rej, encode_registered(STATUS_ID_IN_USE));

        // After one missed keep-alive (>= takeover_after), a restarted server with a new secret can take over
        let t_restart = t0 + Duration::from_secs(8);
        let (dst, ack) = r.handle_packet(srv, &encode_register("island-1", &[8u8; 16]), t_restart).unwrap();
        assert_eq!(dst, srv);
        assert_eq!(ack, encode_registered(STATUS_OK));
        // Restore original secret for the rest of this test
        let t_back = t_restart + Duration::from_secs(8);
        let (_, ack) = r.handle_packet(srv, &encode_register("island-1", &secret), t_back).unwrap();
        assert_eq!(ack, encode_registered(STATUS_OK));
        let t0 = t_back;

        // Two clients send ROUTE and exchange NXWL datagrams
        assert!(r.handle_packet(cli1, &encode_route(0x1111, "island-1"), t0).is_none());
        assert!(r.handle_packet(cli2, &encode_route(0x2222, "island-1"), t0).is_none());

        let p1 = fake_wl_packet(0x1111, b"hello1");
        let (dst, fwd) = r.handle_packet(cli1, &p1, t0).unwrap();
        assert_eq!(dst, srv);
        assert_eq!(fwd, p1);

        let p2 = fake_wl_packet(0x2222, b"hello2");
        let (dst, fwd) = r.handle_packet(cli2, &p2, t0).unwrap();
        assert_eq!(dst, srv);
        assert_eq!(fwd, p2);

        // Server answers client 1 and client 2
        let a1 = fake_wl_packet(0x1111, b"welcome1");
        let (dst, fwd) = r.handle_packet(srv, &a1, t0).unwrap();
        assert_eq!(dst, cli1);
        assert_eq!(fwd, a1);

        let a2 = fake_wl_packet(0x2222, b"welcome2");
        let (dst, fwd) = r.handle_packet(srv, &a2, t0).unwrap();
        assert_eq!(dst, cli2);
        assert_eq!(fwd, a2);

        assert_eq!(r.stats().forwarded_c2s, 2);
        assert_eq!(r.stats().forwarded_s2c, 2);
    }

    #[test]
    fn enforces_max_clients_per_server_and_idle_timeout() {
        let mut r = Relay::new(Config {
            quiet: true,
            max_clients_per_server: 4,
            server_timeout: Duration::from_secs(10),
            client_timeout: Duration::from_secs(5),
            ..Default::default()
        });
        let t0 = Instant::now();
        let srv = addr(5000);
        r.handle_packet(srv, &encode_register("world-a", &[1u8; 16]), t0);

        for i in 1..=5u64 {
            r.handle_packet(addr(6000 + i as u16), &encode_route(i, "world-a"), t0);
        }
        assert_eq!(r.stats().routes, 4); // 5th rejected

        // Client 5 cannot forward
        assert!(r.handle_packet(addr(6005), &fake_wl_packet(5, b"no"), t0).is_none());

        // After client_timeout, routes expire; server still alive
        r.prune(t0 + Duration::from_secs(6));
        assert_eq!(r.stats().routes, 0);
        assert_eq!(r.stats().servers, 1);

        // After server_timeout, server expires too
        r.prune(t0 + Duration::from_secs(11));
        assert_eq!(r.stats().servers, 0);
    }

    #[test]
    fn real_udp_sockets_server_and_two_clients() {
        let relay_sock = UdpSocket::bind("127.0.0.1:0").unwrap();
        let relay_addr = relay_sock.local_addr().unwrap();
        let stop = Arc::new(AtomicBool::new(false));
        let stop_bg = stop.clone();
        let handle = std::thread::spawn(move || {
            let _ = serve_socket(relay_sock, Config { quiet: true, ..Default::default() }, stop_bg);
        });

        let srv = UdpSocket::bind("127.0.0.1:0").unwrap();
        let cli1 = UdpSocket::bind("127.0.0.1:0").unwrap();
        let cli2 = UdpSocket::bind("127.0.0.1:0").unwrap();
        for s in [&srv, &cli1, &cli2] {
            s.set_read_timeout(Some(Duration::from_secs(2))).unwrap();
        }

        // Server registers
        srv.send_to(&encode_register("live-island", &[0x42; 16]), relay_addr).unwrap();
        let mut buf = [0u8; 256];
        let (n, _) = srv.recv_from(&mut buf).unwrap();
        assert_eq!(&buf[..n], &encode_registered(STATUS_OK));

        // Client 1 & Client 2 send ROUTE + NXWL CONNECT
        cli1.send_to(&encode_route(0xAAAA_0001, "live-island"), relay_addr).unwrap();
        cli1.send_to(&fake_wl_packet(0xAAAA_0001, b"bot-one"), relay_addr).unwrap();
        cli2.send_to(&encode_route(0xBBBB_0002, "live-island"), relay_addr).unwrap();
        cli2.send_to(&fake_wl_packet(0xBBBB_0002, b"bot-two"), relay_addr).unwrap();

        // Server receives both and replies to each by token
        for _ in 0..2 {
            let (_n, from) = srv.recv_from(&mut buf).unwrap();
            assert_eq!(from, relay_addr);
            let tok = u64::from_le_bytes(buf[8..16].try_into().unwrap());
            let reply = fake_wl_packet(tok, if tok == 0xAAAA_0001 { b"ok-one" } else { b"ok-two" });
            srv.send_to(&reply, relay_addr).unwrap();
        }

        let (n1, _) = cli1.recv_from(&mut buf).unwrap();
        assert_eq!(&buf[16..n1], b"ok-one");
        let (n2, _) = cli2.recv_from(&mut buf).unwrap();
        assert_eq!(&buf[16..n2], b"ok-two");

        stop.store(true, Ordering::Relaxed);
        handle.join().unwrap();
    }
}
