// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
//! The relay's rules with a made-up clock, and the server over real sockets on this machine.

use crate::auth::{hmac, join_proof};
use crate::hub::Hub;
use crate::wire::{e, left, room_info, t, u, vip, Create, Game, In, Out, MAX_FRAME, TRAILER, UDP_MAX};
use crate::{Config, RelayServer};
use std::io::{Read, Write};
use std::net::{Ipv4Addr, SocketAddr, TcpStream, UdpSocket};
use std::time::{Duration, Instant};

const GAME: Game = Game { build: [1; 16], mods: [0; 8] };
const OPEN: [u8; 16] = [0; 16];

/// A room code's keys as the players make them (runtime/src/net/relay_auth.cpp room_keys).
struct Keys {
    prk: [u8; 32],
    room_id: [u8; 16],
    join_key: [u8; 16],
}

fn expand(prk: &[u8; 32], info: &[&[u8]]) -> [u8; 32] {
    hmac(prk, &[&info.concat(), &[1]])
}

fn keys(room_key: &[u8; 16]) -> Keys {
    let prk = hmac(b"pkpal relay v4", &[room_key]);
    let first = |label: &[u8]| expand(&prk, &[label])[..16].try_into().unwrap();
    Keys { prk, room_id: first(b"room id"), join_key: first(b"join key") }
}

fn run<const N: usize>(first: u8) -> [u8; N] {
    std::array::from_fn(|i| first + i as u8)
}

// ---- messages a game sends -----------------------------------------------------------------------------------------------------------------

fn hello(version: u8, password: &str, code: &[u8; 16]) -> Vec<u8> {
    Out::frame(t::HELLO).u8(version).u8(0).str("test").str(password).raw(code).finish()
}

fn scan(g: &Game) -> Vec<u8> {
    Out::frame(t::SCAN).u64(0).u16(0xFFFF).raw(&g.build).raw(&g.mods).finish()
}

fn spec(max: u8, join_key: [u8; 16]) -> Create {
    Create { comm_id: 9, scene: 5, comm_version: 2, max, security: 1, pass: [3; 16], game: GAME, join_key, nick: "Host".into(), adv: vec![7; 384] }
}

fn create(c: &Create) -> Vec<u8> {
    let o = Out::frame(t::CREATE).u64(c.comm_id).u16(c.scene).u16(c.comm_version).u8(c.max).u8(c.security).raw(&c.pass);
    o.raw(&c.game.build).raw(&c.game.mods).raw(&c.join_key).str(&c.nick).blob(&c.adv).finish()
}

fn join(room: u32, g: &Game, proof: &[u8; 16]) -> Vec<u8> {
    Out::frame(t::JOIN).u32(room).u16(2).raw(&[3; 16]).raw(&g.build).raw(&g.mods).raw(proof).str("Guest").finish()
}

// ---- the rules, without sockets --------------------------------------------------------------------------------------------------------------

type Frame = (u8, Vec<u8>);

fn split(mut b: &[u8]) -> Vec<Frame> {
    let mut v = Vec::new();
    while let Some((head, rest)) = b.split_first_chunk::<4>() {
        let (f, rest) = rest.split_at(u32::from_le_bytes(*head) as usize);
        assert!(f.len() <= MAX_FRAME);
        v.push((f[0], f[1..].to_vec()));
        b = rest;
    }
    v
}

struct Bench {
    hub: Hub,
    now: Instant,
}

impl Bench {
    fn new(cfg: Config) -> Bench {
        Bench { hub: Hub::new(cfg, "test relay".into()), now: Instant::now() }
    }
    fn say(&mut self, id: u32, f: &[u8]) -> Result<(), String> {
        self.hub.frame(id, &f[4..], self.now)
    }
    fn heard(&mut self, id: u32) -> Vec<Frame> {
        let mut b = Vec::new();
        self.hub.drain(id, &mut b);
        split(&b)
    }
    /// Says `f` and returns the answers.
    fn ask(&mut self, id: u32, f: &[u8]) -> Vec<Frame> {
        self.say(id, f).unwrap();
        self.heard(id)
    }
    /// A client past its HELLO, and its challenge.
    fn client(&mut self, last_octet: u8, code: &[u8; 16]) -> (u32, [u8; 16]) {
        self.now += Duration::from_millis(200); // under the new connections a second one address may open
        let id = self.hub.admit(Ipv4Addr::new(192, 0, 2, last_octet), self.now).unwrap();
        let f = self.ask(id, &hello(4, "", code));
        assert_eq!(f[0].0, t::WELCOME);
        let mut i = In(&f[0].1);
        assert_eq!(i.u32(), Some(id));
        (id, i.arr().unwrap())
    }
    /// An open room of `max` with its host: (host, room).
    fn room(&mut self, max: u8) -> (u32, u32) {
        let (host, _) = self.client(1, &OPEN);
        let f = self.ask(host, &create(&spec(max, OPEN)));
        (host, joined(&f).0)
    }
}

/// JOINED's room, address, node, seat and salt.
fn joined(f: &[Frame]) -> (u32, u32, u8, u32, [u8; 16]) {
    assert_eq!(f[0].0, t::JOINED, "{:?}", f);
    let mut i = In(&f[0].1);
    let j = (i.u32().unwrap(), i.u32().unwrap(), i.u8().unwrap(), i.u32().unwrap(), i.arr().unwrap());
    i.end().unwrap();
    j
}

fn code_of(f: &[Frame]) -> u16 {
    assert_eq!((f.len(), f[0].0), (1, t::ERROR), "{:?}", f);
    In(&f[0].1).u16().unwrap()
}

/// How many rooms are listed, and how many of another build and of other mods there are.
fn listed(f: &[Frame]) -> (usize, u8, u8) {
    let mut n = 0;
    for (k, (kind, p)) in f.iter().enumerate() {
        assert_eq!((*kind, p[0]), (t::ROOM_LIST, (k + 1 < f.len()) as u8));
        n += p[1] as usize;
    }
    (n, f[0].1[2], f[0].1[3])
}

#[test]
fn the_bytes_are_the_games() {
    let text = include_str!("../tests/v4-vectors.txt");
    let vector = |name: &str| {
        let hex = text.lines().find_map(|l| l.strip_prefix(name)?.strip_prefix(' ')).unwrap();
        (0..hex.len()).step_by(2).map(|i| u8::from_str_radix(&hex[i..i + 2], 16).unwrap()).collect::<Vec<u8>>()
    };
    let k = keys(&run(0));
    assert_eq!(k.room_id[..], vector("room_id"));
    assert_eq!(k.join_key[..], vector("join_key"));
    assert_eq!(join_proof(&k.join_key, &run(0x40), 7, 300)[..], vector("proof"));
    let head = Out::default().u64(3 << 32 | 9).u32(vip(300, 2)).u16(1000).u32(vip(300, 1)).u16(2000).0;
    assert_eq!(hmac(&expand(&k.prk, &[b"datagram", &run::<16>(0x50)]), &[&head, b"hello"])[..16], vector("tag"));
    let c = Create {
        comm_id: 0x0123456789ABCDEF,
        comm_version: 0x1002,
        game: Game { build: run(0x60), mods: run(0x70) },
        adv: vec![1, 2, 3],
        ..spec(4, OPEN)
    };
    let info = room_info(300, &c, true, [(1, "Host"), (3, "Guest")].into_iter());
    assert_eq!(Out::frame(t::ROOM_STATE).raw(&info).finish(), vector("room_state"));
}

#[test]
fn messages_read_back_and_malformed_ones_end_the_connection() {
    let c = spec(8, [9; 16]);
    assert_eq!(Create::read(&create(&c)[5..]).unwrap(), c);
    for bad in [
        create(&spec(9, OPEN)),
        create(&spec(0, OPEN)),
        create(&Create { adv: vec![0; 385], ..spec(8, OPEN) }),
        create(&Create { nick: "n".repeat(33), ..spec(8, OPEN) }),
        Out::frame(t::SCAN).u64(0).finish(),
        Out::frame(t::JOIN).finish(),
        Out::frame(t::DATAGRAM).u16(1).u32(1).u16(1).u16(5).u8(0).finish(),
        Out::frame(t::PING).u8(1).finish(),
        Out::frame(t::LEAVE).u8(1).finish(),
        Out::frame(t::UDP_MODE).u8(2).finish(),
        Out::frame(0x55).finish(),
        hello(4, "", &OPEN), // a second one
    ] {
        let mut b = Bench::new(Config::default());
        let (id, _) = b.client(1, &OPEN);
        assert!(b.say(id, &bad).is_err());
        assert_eq!(code_of(&b.heard(id)), e::BAD_FRAME);
    }
}

#[test]
fn another_version_is_told_to_update() {
    let mut b = Bench::new(Config::default());
    for (version, word) in [(2, "newer"), (3, "newer"), (5, "older")] {
        let id = b.hub.admit(Ipv4Addr::LOCALHOST, b.now).unwrap();
        // v2 and v3 began with a 16-bit version, then two strings
        let old = Out::frame(t::HELLO).u16(version).str("build").str("name").str("").finish();
        assert!(b.say(id, &old).unwrap_err().contains(&version.to_string()));
        let f = b.heard(id);
        assert_eq!(code_of(&f), e::VERSION);
        let text = String::from_utf8_lossy(&f[0].1[3..]).to_string();
        assert!(text.starts_with("Update needed") && text.contains(word), "{}", text);
    }
}

#[test]
fn a_room_holds_what_its_game_says_and_the_host_closes_it() {
    let mut b = Bench::new(Config::default());
    let (host, room) = b.room(3);
    let guests: Vec<u32> = (2..5).map(|n| b.client(n, &OPEN).0).collect();
    let j = joined(&b.ask(guests[0], &join(room, &GAME, &OPEN)));
    assert_eq!((j.1, j.2, j.3, j.4), (vip(room, 2), 1, 2, OPEN));
    assert_eq!(joined(&b.ask(guests[1], &join(room, &GAME, &OPEN))).2, 2);
    assert_eq!(code_of(&b.ask(guests[2], &join(room, &GAME, &OPEN))), e::FULL);
    assert_eq!(listed(&b.ask(guests[2], &scan(&GAME))).0, 0, "a full room is not listed");
    // a guest who comes back takes the free place with a new seat, so its datagram counters start above the old ones
    b.ask(guests[0], &Out::frame(t::LEAVE).finish());
    let again = joined(&b.ask(guests[0], &join(room, &GAME, &OPEN)));
    assert_eq!((again.2, again.3), (1, 4));
    // turned away: out, and not in again
    b.heard(guests[1]);
    let not_host = b.ask(guests[0], &Out::frame(t::REJECT).u32(vip(room, 3)).finish());
    assert_eq!(not_host.last().unwrap().1[..2], e::NOT_HOST.to_le_bytes());
    b.ask(host, &Out::frame(t::REJECT).u32(vip(room, 3)).finish());
    assert_eq!(b.heard(guests[1]), [(t::LEFT, left::REJECTED.to_le_bytes().to_vec())]);
    assert_eq!(code_of(&b.ask(guests[1], &join(room, &GAME, &OPEN))), e::REJECTED);
    b.heard(guests[0]);
    b.hub.remove(host);
    assert_eq!(b.heard(guests[0]), [(t::LEFT, left::HOST_CLOSED.to_le_bytes().to_vec())]);
    assert_eq!(code_of(&b.ask(guests[0], &join(room, &GAME, &OPEN))), e::NO_ROOM);
    assert_eq!(b.hub.stats().rooms, 0);
}

#[test]
fn only_equal_games_meet() {
    let mut b = Bench::new(Config::default());
    let (_, room) = b.room(4);
    let (id, _) = b.client(2, &OPEN);
    let other_build = Game { build: [2; 16], ..GAME };
    let other_mods = Game { mods: [2; 8], ..GAME };
    assert_eq!(listed(&b.ask(id, &scan(&GAME))), (1, 0, 0));
    assert_eq!(listed(&b.ask(id, &scan(&other_build))), (0, 1, 0));
    assert_eq!(listed(&b.ask(id, &scan(&other_mods))), (0, 0, 1));
    assert_eq!(code_of(&b.ask(id, &join(room, &other_build, &OPEN))), e::BUILD);
    assert_eq!(code_of(&b.ask(id, &join(room, &other_mods, &OPEN))), e::MODS);
}

#[test]
fn a_long_list_comes_in_several_frames_and_the_limits_hold() {
    let mut b = Bench::new(Config { max_rooms: 70, max_clients: 72, ..Config::default() });
    for n in 0..70 {
        let (id, _) = b.client(n, &OPEN);
        joined(&b.ask(id, &create(&spec(8, OPEN))));
    }
    let (id, _) = b.client(100, &OPEN);
    assert_eq!(code_of(&b.ask(id, &create(&spec(8, OPEN)))), e::FULL, "no free room");
    let f = b.ask(id, &scan(&GAME));
    assert!(f.len() > 1);
    assert_eq!(listed(&f).0, 64);
    b.client(101, &OPEN);
    let full = b.hub.admit(Ipv4Addr::new(192, 0, 2, 102), b.now).unwrap_err();
    assert_eq!(code_of(&split(&full)), e::FULL);
}

#[test]
fn one_address_has_its_own_limits() {
    let ip = Ipv4Addr::new(192, 0, 2, 1);
    let mut b = Bench::new(Config { max_per_ip: 2, ..Config::default() });
    b.client(1, &OPEN);
    let (id, _) = b.client(1, &OPEN);
    assert_eq!(code_of(&split(&b.hub.admit(ip, b.now).unwrap_err())), e::FULL);
    b.now += Duration::from_secs(1);
    let answered = (0..20).filter(|_| b.hub.admit(ip, b.now).is_err_and(|a| !a.is_empty())).count();
    assert_eq!(answered, 10, "past ten a second nothing is answered");
    for _ in 0..120 {
        listed(&b.ask(id, &scan(&GAME)));
    }
    assert_eq!(code_of(&b.ask(id, &scan(&GAME))), e::RATE);
    b.now += Duration::from_secs(60);
    assert_eq!(listed(&b.ask(id, &scan(&GAME))).0, 0);
}

#[test]
fn a_room_with_a_code_is_seen_and_joined_with_the_code_only() {
    let mut b = Bench::new(Config::default());
    let (k, wrong) = (keys(&[5; 16]), keys(&[6; 16]));
    let (host, _) = b.client(1, &k.room_id);
    let (room, _, _, _, salt) = joined(&b.ask(host, &create(&spec(8, k.join_key))));
    assert_ne!(salt, OPEN);
    let (stranger, challenge) = b.client(2, &OPEN);
    assert_eq!(listed(&b.ask(stranger, &scan(&GAME))), (0, 0, 0));
    assert_eq!(code_of(&b.ask(stranger, &join(room, &GAME, &OPEN))), e::ROOM_CODE);
    assert_eq!(code_of(&b.ask(stranger, &join(room, &GAME, &join_proof(&wrong.join_key, &challenge, stranger, room)))), e::ROOM_CODE);

    let (friend, challenge) = b.client(3, &k.room_id);
    assert_eq!(listed(&b.ask(friend, &scan(&GAME))).0, 1);
    let proof = join_proof(&k.join_key, &challenge, friend, room);
    joined(&b.ask(friend, &join(room, &GAME, &proof)));
    // the same proof again, from another connection that recorded it
    let (thief, _) = b.client(4, &k.room_id);
    assert_eq!(code_of(&b.ask(thief, &join(room, &GAME, &proof))), e::ROOM_CODE);
    // a host that names a code must give the key its visitors are checked with
    assert!(b.say(thief, &create(&spec(8, OPEN))).is_err());
}

#[test]
fn guessing_codes_ends_the_connection_and_then_shuts_out_the_address() {
    let mut b = Bench::new(Config::default());
    let k = keys(&[5; 16]);
    let (host, _) = b.client(1, &k.room_id);
    let room = joined(&b.ask(host, &create(&spec(8, k.join_key)))).0;
    for _ in 0..6 {
        let (id, _) = b.client(2, &OPEN);
        for _ in 0..4 {
            assert_eq!(code_of(&b.ask(id, &join(room, &GAME, &[1; 16]))), e::ROOM_CODE);
        }
        assert!(b.say(id, &join(room, &GAME, &[1; 16])).is_err());
        assert_eq!(code_of(&split(&b.hub.remove(id))), e::RATE);
    }
    let right = |b: &mut Bench, octet| {
        let (id, challenge) = b.client(octet, &k.room_id);
        let r = b.say(id, &join(room, &GAME, &join_proof(&k.join_key, &challenge, id, room)));
        b.hub.remove(id);
        r.is_ok()
    };
    assert!(!right(&mut b, 2), "30 wrong codes from this address: even the right one waits");
    assert!(right(&mut b, 3), "another address does not");
    b.now += Duration::from_secs(600);
    b.hub.prune(b.now);
    assert!(right(&mut b, 2));
}

#[test]
fn silence_and_floods_end_a_connection() {
    let mut b = Bench::new(Config::default());
    let (id, _) = b.client(1, &OPEN);
    let mute = b.hub.admit(Ipv4Addr::LOCALHOST, b.now).unwrap();
    let late = |b: &Bench| [mute, id].into_iter().filter(|id| b.hub.late(*id, b.now).is_some()).collect::<Vec<_>>();
    b.now += Duration::from_secs(9);
    assert!(late(&b).is_empty());
    b.now += Duration::from_secs(1);
    assert_eq!(late(&b), [mute], "no HELLO in 10 s");
    b.hub.remove(mute);
    assert_eq!(b.ask(id, &Out::frame(t::PING).u32(77).finish()), [(t::PONG, vec![77, 0, 0, 0])]);
    b.now += Duration::from_millis(14_900);
    assert!(late(&b).is_empty(), "the PING counted");
    b.now += Duration::from_millis(100);
    assert_eq!(late(&b), [id]);
    let (id, _) = b.client(1, &OPEN);
    let ping = Out::frame(t::PING).u32(1).finish();
    let sent = (0..3000).take_while(|_| b.say(id, &ping).is_ok()).count();
    assert!((1990..=2000).contains(&sent), "{}", sent);
    let (id, _) = b.client(1, &OPEN);
    let big = Out::frame(t::DATAGRAM).u16(1).u32(1).u16(1).blob(&[0; 4096 + TRAILER]).finish();
    let sent = (0..3000).take_while(|_| b.say(id, &big).is_ok()).count();
    assert!((120..=128).contains(&sent), "512 KiB a second: {}", sent);
    // one that takes nothing in
    let (id, _) = b.client(1, &OPEN);
    for _ in 0..90 {
        b.now += Duration::from_secs(1);
        (0..2000).for_each(|_| b.say(id, &ping).unwrap());
    }
    assert_eq!(b.hub.late(id, b.now).unwrap(), "too slow");
}

// ---- over sockets ----------------------------------------------------------------------------------------------------------------------------

struct Player(TcpStream);

impl Player {
    fn connect(at: SocketAddr, password: &str) -> Player {
        let mut s = TcpStream::connect(at).unwrap();
        s.set_read_timeout(Some(Duration::from_secs(5))).unwrap();
        s.write_all(&hello(4, password, &OPEN)).unwrap();
        Player(s)
    }
    fn say(&mut self, f: &[u8]) {
        self.0.write_all(f).unwrap();
    }
    /// The next frame, or None once the relay closed.
    fn next(&mut self) -> Option<Frame> {
        let mut n = [0; 4];
        self.0.read_exact(&mut n).ok()?;
        let mut f = vec![0; u32::from_le_bytes(n) as usize];
        self.0.read_exact(&mut f).unwrap();
        Some((f[0], f[1..].to_vec()))
    }
    fn until(&mut self, kind: u8) -> Vec<u8> {
        loop {
            let (k, p) = self.next().expect("closed");
            if k == kind {
                return p;
            }
        }
    }
}

fn start(cfg: Config) -> RelayServer {
    RelayServer::start("127.0.0.1:0", cfg, 0).unwrap()
}

fn sent(from: u32, to: u32, data: &[u8]) -> Vec<u8> {
    Out::default().u32(from).u16(10).u32(to).u16(20).blob(data).0
}

#[test]
fn datagrams_reach_the_room_over_tcp_and_udp() {
    let srv = start(Config::default());
    let at = srv.local_addr();
    let [mut host, mut a, mut c] = [(); 3].map(|_| Player::connect(at, ""));
    host.say(&create(&spec(8, OPEN)));
    let room = In(&host.until(t::JOINED)).u32().unwrap();
    let mut token = 0;
    for p in [&mut a, &mut c] {
        p.until(t::WELCOME);
        p.say(&join(room, &GAME, &OPEN));
        p.until(t::JOINED);
        token = In(&p.until(t::UDP_OFFER)).u64().unwrap(); // the last one's: c
    }
    let datagram = |to: u32, data: &[u8]| Out::frame(t::DATAGRAM).u16(10).u32(to).u16(20).blob(data).finish();
    // to one member, then to all: never back to the sender, and in order
    a.say(&datagram(vip(room, 1), b"one"));
    a.say(&datagram(vip(room, 255), b"all"));
    assert_eq!(host.until(t::SDATAGRAM), sent(vip(room, 2), vip(room, 1), b"one"));
    assert_eq!(host.until(t::SDATAGRAM), sent(vip(room, 2), vip(room, 255), b"all"));
    assert_eq!(c.until(t::SDATAGRAM), sent(vip(room, 2), vip(room, 255), b"all"));

    // c goes over to UDP
    let s = UdpSocket::bind("127.0.0.1:0").unwrap();
    s.set_read_timeout(Some(Duration::from_secs(5))).unwrap();
    s.connect(at).unwrap();
    let mut buf = [0; 2000];
    s.send(&Out::default().u8(u::HELLO).u64(!token).0).unwrap(); // not a token: no answer
    s.send(&Out::default().u8(u::HELLO).u64(token).0).unwrap();
    let n = s.recv(&mut buf).unwrap();
    assert_eq!(buf[..n], Out::default().u8(u::ACK).u64(token).0);
    c.say(&Out::frame(t::UDP_MODE).u8(1).finish());
    c.say(&Out::frame(t::PING).u32(1).finish());
    c.until(t::PONG);
    a.say(&datagram(vip(room, 3), b"fast"));
    let n = s.recv(&mut buf).unwrap();
    assert_eq!(buf[..n], Out::default().u8(u::SDATA).u64(token).u32(vip(room, 2)).u16(10).u32(vip(room, 3)).u16(20).raw(b"fast").0);
    // one that would need fragments comes over TCP
    let big = vec![9; UDP_MAX];
    a.say(&datagram(vip(room, 3), &big));
    assert_eq!(c.until(t::SDATAGRAM), sent(vip(room, 2), vip(room, 3), &big));
    s.send(&Out::default().u8(u::DATA).u64(token).u16(10).u32(vip(room, 1)).u16(20).raw(b"up").0).unwrap();
    assert_eq!(host.until(t::SDATAGRAM), sent(vip(room, 3), vip(room, 1), b"up"));
    let status = srv.status();
    assert_eq!((status.clients, status.stats.rooms, status.stats.players, status.udp), (3, 1, 3, true));
}

/// A player in `room` whose datagrams go over UDP: (connection, UDP socket, token).
fn udp_player(at: SocketAddr, room: u32) -> (Player, UdpSocket, u64) {
    let mut p = Player::connect(at, "");
    p.until(t::WELCOME);
    p.say(&join(room, &GAME, &OPEN));
    let token = In(&p.until(t::UDP_OFFER)).u64().unwrap();
    let s = UdpSocket::bind("127.0.0.1:0").unwrap();
    s.set_read_timeout(Some(Duration::from_secs(5))).unwrap();
    s.connect(at).unwrap();
    s.send(&Out::default().u8(u::HELLO).u64(token).0).unwrap();
    s.recv(&mut [0; 100]).unwrap();
    p.say(&Out::frame(t::UDP_MODE).u8(1).finish());
    p.say(&Out::frame(t::PING).u32(1).finish());
    p.until(t::PONG);
    (p, s, token)
}

#[test]
fn a_gone_player_and_long_packets_do_not_hold_up_the_others() {
    let srv = start(Config::default());
    let mut host = Player::connect(srv.local_addr(), "");
    host.say(&create(&spec(8, OPEN)));
    let room = In(&host.until(t::JOINED)).u32().unwrap();
    let [(_a, a, token), (_gone, gone, _), (_c, c, _)] = [(); 3].map(|_| udp_player(srv.local_addr(), room));
    drop(gone); // nobody listens there now, and the relay still sends to it
    let datagram = |to: u8, data: &[u8]| Out::default().u8(u::DATA).u64(token).u16(10).u32(vip(room, to)).u16(20).raw(data).0;
    let asked = Instant::now();
    let mut buf = [0; 2000];
    for i in 0..50 {
        a.send(&datagram(3, b"lost")).unwrap();
        a.send(&[0; UDP_MAX + 100]).unwrap();
        a.send(&datagram(4, &[i])).unwrap();
        let n = c.recv(&mut buf).unwrap();
        assert_eq!(buf[n - 1], i);
    }
    assert!(asked.elapsed() < Duration::from_millis(900), "a pause for each such packet: {:?}", asked.elapsed());
}

#[test]
fn quiet_players_stay_and_a_stop_does_not_wait_for_them() {
    let mut srv = start(Config::default());
    let mut quiet = [(); 3].map(|_| Player::connect(srv.local_addr(), ""));
    quiet.iter_mut().for_each(|p| drop(p.until(t::WELCOME)));
    std::thread::sleep(Duration::from_millis(1800)); // several waits of the relay without a byte
    assert_eq!(srv.status().clients, 3);
    for p in &mut quiet {
        let asked = Instant::now();
        p.say(&Out::frame(t::PING).u32(5).finish());
        assert_eq!(p.until(t::PONG), [5, 0, 0, 0]);
        assert!(asked.elapsed() < Duration::from_millis(250), "{:?}", asked.elapsed());
    }
    let asked = Instant::now();
    srv.stop();
    assert!(asked.elapsed() < Duration::from_millis(1500), "{:?}", asked.elapsed());
    quiet.iter_mut().for_each(|p| assert_eq!(p.next(), None));
}

#[test]
fn a_refused_player_gets_the_reason_before_the_connection_closes() {
    let srv = start(Config { password: "secret".into(), ..Config::default() });
    let mut p = Player::connect(srv.local_addr(), "wrong");
    assert_eq!(p.next().unwrap().1[..2], e::PASSWORD.to_le_bytes());
    assert_eq!(p.next(), None);
    let mut p = Player::connect(srv.local_addr(), "secret");
    p.until(t::WELCOME);
    p.say(b"\xff\xff\xff\xff not a frame");
    assert_eq!(p.next().unwrap().1[..2], e::BAD_FRAME.to_le_bytes());
    assert_eq!(p.next(), None);
}

#[test]
fn a_stop_tells_the_rooms_and_frees_the_port() {
    let mut srv = start(Config::default());
    let at = srv.local_addr();
    let mut p = Player::connect(at, "");
    p.say(&create(&spec(8, OPEN)));
    p.until(t::ROOM_STATE);
    let asked = Instant::now();
    srv.stop();
    assert!(asked.elapsed() < Duration::from_secs(2), "with a player still connected");
    assert_eq!(p.until(t::LEFT), left::SHUTDOWN.to_le_bytes());
    RelayServer::start(at, Config::default(), 0).unwrap();
}
