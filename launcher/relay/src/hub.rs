// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
//! The relay's rules (RELAY_PROTOCOL.md): who is connected, the rooms, what each message does and every limit. No TCP and no waiting here: the
//! server (server.rs) feeds it frames and packets with the time, and sends what each client's `out` collects when `wake` rings.

use crate::auth;
use crate::random::os_random;
use crate::wire::{self, e, error, left, t, u, vip, Create, Game, In, Join, Out};
use crate::Config;
use std::collections::{BTreeMap, HashMap, HashSet};
use std::net::{Ipv4Addr, SocketAddrV4, UdpSocket};
use std::sync::{Arc, Condvar};
use std::time::{Duration, Instant};

const SECOND: Duration = Duration::from_secs(1);
const MINUTE: Duration = Duration::from_secs(60);
/// A client says HELLO within this, and then something (a PING at least) every IDLE.
const HELLO_TIME: Duration = Duration::from_secs(10);
const IDLE: Duration = Duration::from_secs(15);
const FRAMES_PER_S: u32 = 2000;
const PACKETS_PER_S: u32 = 2000;
const BYTES_PER_S: u32 = 512 * 1024;
/// A client that lets this much wait is too slow and goes.
const OUT_MAX: usize = 1 << 20;
const NEW_PER_S: u32 = 10;
const LISTS_PER_MIN: u32 = 120;
const CODE_FAILS_PER_CLIENT: u32 = 5;
const CODE_FAILS_PER_ADDR: u32 = 30;
const CODE_FAIL_TIME: Duration = Duration::from_secs(600);
const MAX_ROOM_ID: u32 = 0xFFFF;
const NO_KEY: [u8; 16] = [0; 16];

/// How often something happened since `since`; counting starts again after `span`.
struct Window {
    since: Instant,
    n: u32,
}

impl Window {
    fn new(now: Instant) -> Window {
        Window { since: now, n: 0 }
    }
    fn count(&mut self, now: Instant, span: Duration) -> u32 {
        if now - self.since >= span {
            *self = Window::new(now);
        }
        self.n
    }
    fn add(&mut self, k: u32, now: Instant, span: Duration) -> u32 {
        self.n = self.count(now, span).saturating_add(k);
        self.n
    }
}

/// What one IPv4 address did lately; kept while it has a connection or wrong codes to its name.
struct Addr {
    clients: usize,
    new: Window,
    lists: Window,
    code_fails: Window,
}

struct Client {
    ip: Ipv4Addr,
    out: Vec<u8>,
    wake: Arc<Condvar>,
    since: Instant,
    heard: Instant,
    hello: bool,
    challenge: [u8; 16],
    code: [u8; 16], // HELLO's room id: the rooms with this code are listed to it (zeros: none)
    nick: String,   // CREATE's or JOIN's
    seat: Option<(u32, u8)>, // room and host octet (1: the host)
    code_fails: u32,
    frames: Window,
    bytes: Window,
    packets: Window,
    token: u64, // UDP, while in a room (0: none)
    udp: Option<SocketAddrV4>, // proved the token
    udp_on: bool,
}

impl Client {
    fn push(&mut self, f: &[u8]) {
        if self.out.len() <= OUT_MAX {
            self.out.extend_from_slice(f);
            self.wake.notify_one();
        }
    }
}

struct Room {
    spec: Create,
    code: [u8; 16], // the host's room id; zeros: open to everyone
    salt: [u8; 16], // zeros in an open room
    seats: u32,                 // given so far: each entry gets the next
    members: BTreeMap<u8, u32>, // host octet -> client
    rejected: HashSet<u32>,
}

impl Room {
    fn has_code(&self) -> bool {
        self.code != NO_KEY
    }
    fn full(&self) -> bool {
        self.members.len() >= self.spec.max.into()
    }
}

/// Counters since the start, and what is open now.
#[derive(Clone, Default, serde::Serialize)]
pub struct Stats {
    pub rooms: usize,
    pub players: usize,
    pub rooms_opened: u64,
    pub lists: u64,
    pub refused: u64,
    pub tcp_bytes: u64,
    pub udp_bytes: u64,
}

/// Why a connection ends, for the log.
pub type End = String;
type Done = Result<(), End>;

/// One game datagram's addresses, and its payload with whatever tag the players put behind it.
struct Datagram<'a> {
    src_port: u16,
    dst_ip: u32,
    dst_port: u16,
    data: &'a [u8],
}

impl<'a> Datagram<'a> {
    fn read_head(i: &mut In<'a>) -> Option<(u16, u32, u16)> {
        Some((i.u16()?, i.u32()?, i.u16()?))
    }
}

pub struct Hub {
    cfg: Config,
    name: String,
    udp: Option<UdpSocket>,
    clients: HashMap<u32, Client>,
    rooms: BTreeMap<u32, Room>,
    tokens: HashMap<u64, u32>,
    addrs: HashMap<Ipv4Addr, Addr>,
    last_client: u32,
    last_room: u32,
    stats: Stats,
}

fn random<const N: usize>() -> Option<[u8; N]> {
    let mut b = [0; N];
    os_random(&mut b).ok().map(|_| b)
}

impl Hub {
    /// `name` goes out in WELCOME: it names this run of the relay, so the game never takes two relays for one.
    pub fn new(cfg: Config, name: String) -> Hub {
        Hub {
            cfg,
            name,
            udp: None,
            clients: HashMap::new(),
            rooms: BTreeMap::new(),
            tokens: HashMap::new(),
            addrs: HashMap::new(),
            last_client: 0,
            last_room: 0,
            stats: Stats::default(),
        }
    }

    pub fn set_udp(&mut self, s: UdpSocket) {
        self.udp = Some(s);
    }

    pub fn log(&self, line: &str) {
        if let Some(f) = &self.cfg.log {
            f(line)
        }
    }

    pub fn clients(&self) -> usize {
        self.clients.len()
    }

    pub fn stats(&self) -> Stats {
        let players = self.rooms.values().map(|r| r.members.len()).sum();
        Stats { rooms: self.rooms.len(), players, ..self.stats.clone() }
    }

    /// Hands over what waits for `id` (appended to `to`). False: the client is gone.
    pub fn drain(&mut self, id: u32, to: &mut Vec<u8>) -> bool {
        let Some(c) = self.clients.get_mut(&id) else { return false };
        self.stats.tcp_bytes += c.out.len() as u64;
        to.append(&mut c.out);
        true
    }

    /// Rings when something waits for `id`, and when it is gone.
    pub fn wake(&self, id: u32) -> Arc<Condvar> {
        self.clients[&id].wake.clone()
    }

    // ---- connections ----------------------------------------------------------------------------------------------------------------

    /// A new connection. Err: refused, with the answer to send first (empty: none, the address opens too many).
    pub fn admit(&mut self, ip: Ipv4Addr, now: Instant) -> Result<u32, Vec<u8>> {
        let all = self.clients.len();
        let window = || Window::new(now);
        let a = self.addrs.entry(ip).or_insert_with(|| Addr { clients: 0, new: window(), lists: window(), code_fails: window() });
        if a.new.add(1, now, SECOND) > NEW_PER_S {
            self.stats.refused += 1;
            return Err(Vec::new());
        }
        if all >= self.cfg.max_clients || a.clients >= self.cfg.max_per_ip {
            self.stats.refused += 1;
            return Err(error(e::FULL, "The relay is full."));
        }
        let Some(challenge) = random() else { return Err(Vec::new()) };
        a.clients += 1;
        self.last_client += 1;
        let c = Client {
            ip,
            out: Vec::new(),
            wake: Arc::default(),
            since: now,
            heard: now,
            hello: false,
            challenge,
            code: NO_KEY,
            nick: String::new(),
            seat: None,
            code_fails: 0,
            frames: window(),
            bytes: window(),
            packets: window(),
            token: 0,
            udp: None,
            udp_on: false,
        };
        self.clients.insert(self.last_client, c);
        Ok(self.last_client)
    }

    /// The connection of `id` ended: it leaves its room. What still waits for it (an ERROR) is returned.
    pub fn remove(&mut self, id: u32) -> Vec<u8> {
        self.leave(id);
        let Some(c) = self.clients.remove(&id) else { return Vec::new() };
        if let Some(a) = self.addrs.get_mut(&c.ip) {
            a.clients -= 1;
        }
        c.wake.notify_one();
        c.out
    }

    /// Why the connection of `id` has to end by now, if it has to. Ask a few times a second.
    pub fn late(&self, id: u32, now: Instant) -> Option<End> {
        let c = self.clients.get(&id)?;
        let why = if !c.hello && now - c.since >= HELLO_TIME {
            "no HELLO in time"
        } else if now - c.heard >= IDLE {
            "silent for too long"
        } else if c.out.len() > OUT_MAX {
            "too slow"
        } else {
            return None;
        };
        Some(why.into())
    }

    /// Forgets the addresses with nothing left to count. Call it now and then.
    pub fn prune(&mut self, now: Instant) {
        self.addrs.retain(|_, a| a.clients > 0 || a.code_fails.count(now, CODE_FAIL_TIME) > 0 || now - a.lists.since < MINUTE || now - a.new.since < SECOND);
    }

    /// The relay stops: everyone in a room is told, and the rooms are gone.
    pub fn shutdown(&mut self) {
        for r in std::mem::take(&mut self.rooms).into_values() {
            for id in r.members.into_values() {
                self.unseat(id);
                self.send(id, &Out::frame(t::LEFT).u16(left::SHUTDOWN).finish());
            }
        }
    }

    fn send(&mut self, id: u32, f: &[u8]) {
        if let Some(c) = self.clients.get_mut(&id) {
            c.push(f);
        }
    }

    // ---- messages ----------------------------------------------------------------------------------------------------------------------

    /// One frame of `id` (type and payload). Err: the connection ends once its `out` is sent.
    pub fn frame(&mut self, id: u32, f: &[u8], now: Instant) -> Done {
        let Some(c) = self.clients.get_mut(&id) else { return Ok(()) };
        c.heard = now;
        if c.frames.add(1, now, SECOND) > FRAMES_PER_S || c.bytes.add(f.len() as u32, now, SECOND) > BYTES_PER_S {
            self.send(id, &error(e::RATE, "Too many messages; disconnected."));
            return Err("over its rate".into());
        }
        let Some((&kind, p)) = f.split_first() else { return self.bad(id, 0) };
        match (c.hello, kind) {
            (false, t::HELLO) => self.hello(id, p),
            (true, t::SCAN) => self.scan(id, p, now),
            (true, t::CREATE) => self.create(id, p),
            (true, t::JOIN) => self.join(id, p, now),
            (true, t::LEAVE) if p.is_empty() => {
                if self.leave(id) {
                    self.send(id, &Out::frame(t::LEFT).u16(left::YOU_LEFT).finish());
                }
                Ok(())
            }
            (true, t::ADVERTISE) => self.advertise(id, p),
            (true, t::REJECT) => self.reject(id, p),
            (true, t::DATAGRAM) => {
                let mut i = In(p);
                let Some(((src_port, dst_ip, dst_port), data)) = Datagram::read_head(&mut i).zip(i.blob()) else { return self.bad(id, kind) };
                if i.end().is_none() || data.len() > wire::MAX_DATA {
                    return self.bad(id, kind);
                }
                self.route(id, Datagram { src_port, dst_ip, dst_port, data });
                Ok(())
            }
            (true, t::PING) if p.len() == 4 => {
                self.send(id, &Out::frame(t::PONG).raw(p).finish());
                Ok(())
            }
            (true, t::UDP_MODE) if matches!(p, [0 | 1]) => {
                c.udp_on = p[0] == 1 && c.udp.is_some(); // only with a proven address
                Ok(())
            }
            _ => self.bad(id, kind),
        }
    }

    fn bad(&mut self, id: u32, kind: u8) -> Done {
        self.send(id, &error(e::BAD_FRAME, "Malformed message."));
        Err(format!("a malformed message (type 0x{:02x})", kind))
    }

    fn hello(&mut self, id: u32, p: &[u8]) -> Done {
        let mut i = In(p);
        let Some(version) = i.u8() else { return self.bad(id, t::HELLO) };
        if version != wire::VERSION {
            // what follows is that version's own: not read
            self.stats.refused += 1;
            let text = if version < wire::VERSION {
                "Update needed: this relay is newer than your game. Update your game."
            } else {
                "Update needed: this relay is older than your game. Whoever runs it has to update it."
            };
            self.send(id, &error(e::VERSION, text));
            return Err(format!("it speaks relay protocol {}, this relay {}", version, wire::VERSION));
        }
        // a zero, the program's build stamp (for a packet trace, not checked), the password, the room id
        let mut rest = || Some((i.u8()?, i.str()?, i.str()?, i.arr()?));
        let read = rest();
        let (Some((_, _, password, code)), Some(())) = (read, i.end()) else { return self.bad(id, t::HELLO) };
        if !self.cfg.password.is_empty() && password != self.cfg.password.as_bytes() {
            self.stats.refused += 1;
            self.send(id, &error(e::PASSWORD, "Wrong relay password."));
            return Err("a wrong password".into());
        }
        let c = self.clients.get_mut(&id).unwrap();
        c.hello = true;
        c.code = code;
        c.push(&Out::frame(t::WELCOME).u32(id).raw(&c.challenge).str(&self.name).finish());
        Ok(())
    }

    /// Open rooms and the rooms with the client's code, not full, that match the filter and run the same game, the newest first; how many
    /// run another build or other mods is told as a number only.
    fn scan(&mut self, id: u32, p: &[u8], now: Instant) -> Done {
        let mut i = In(p);
        let mut read = || Some((i.u64()?, i.u16()?, Game::read(&mut i)?));
        let read = read();
        let (Some((comm_id, scene, game)), Some(())) = (read, i.end()) else { return self.bad(id, t::SCAN) };
        let (ip, code) = (self.clients[&id].ip, self.clients[&id].code);
        if self.addrs.get_mut(&ip).is_some_and(|a| a.lists.add(1, now, MINUTE) > LISTS_PER_MIN) {
            self.send(id, &error(e::RATE, "Too many room lists. Try again in a minute."));
            return Ok(());
        }
        let (mut other_build, mut other_mods) = (0u8, 0u8);
        let mut pages = vec![(0u8, Vec::new())];
        let mut listed = 0;
        for (room, r) in self.rooms.iter().rev() {
            let s = &r.spec;
            if (r.has_code() && !auth::equal(&r.code, &code)) || r.full() {
                continue;
            }
            if (comm_id != 0 && s.comm_id != comm_id) || (scene != 0xFFFF && s.scene != scene) {
                continue;
            }
            if s.game.build != game.build {
                other_build = other_build.saturating_add(1);
            } else if s.game.mods != game.mods {
                other_mods = other_mods.saturating_add(1);
            } else if listed < wire::MAX_LISTED {
                listed += 1;
                let info = self.info(*room, r);
                if pages.last().unwrap().1.len() + info.len() + 5 > wire::MAX_FRAME {
                    pages.push((0, Vec::new()));
                }
                let page = pages.last_mut().unwrap();
                page.0 += 1;
                page.1.extend(info);
            }
        }
        let last = pages.len() - 1;
        for (k, (count, rooms)) in pages.iter().enumerate() {
            let more = (k < last).into();
            self.send(id, &Out::frame(t::ROOM_LIST).u8(more).u8(*count).u8(other_build).u8(other_mods).raw(rooms).finish());
        }
        self.stats.lists += 1;
        Ok(())
    }

    fn create(&mut self, id: u32, p: &[u8]) -> Done {
        let Some(spec) = Create::read(p) else { return self.bad(id, t::CREATE) };
        let c = &self.clients[&id];
        let (code, ip) = (c.code, c.ip);
        if code != NO_KEY && spec.join_key == NO_KEY {
            return self.bad(id, t::CREATE);
        }
        if c.seat.is_some() {
            self.send(id, &error(e::BAD_FRAME, "Already in a room."));
            return Ok(());
        }
        let salt = if code == NO_KEY { Some(NO_KEY) } else { random() }.filter(|_| self.rooms.len() < self.cfg.max_rooms.min(MAX_ROOM_ID as usize));
        let Some(salt) = salt else {
            self.send(id, &error(e::FULL, "The relay has no free room."));
            return Ok(());
        };
        // the next free number after the last one given, so a visitor with an old list does not land in another room
        let room = loop {
            self.last_room = self.last_room % MAX_ROOM_ID + 1;
            if !self.rooms.contains_key(&self.last_room) {
                break self.last_room;
            }
        };
        let nick = spec.nick.clone();
        self.rooms.insert(room, Room { spec, code, salt, seats: 0, members: BTreeMap::new(), rejected: HashSet::new() });
        self.stats.rooms_opened += 1;
        self.log(&format!("room {} opened from {}{}", room, ip, if code == NO_KEY { "" } else { " (room code)" }));
        self.seat(id, room, 1, nick);
        Ok(())
    }

    fn join(&mut self, id: u32, p: &[u8], now: Instant) -> Done {
        let Some(j) = Join::read(p) else { return self.bad(id, t::JOIN) };
        let c = &self.clients[&id];
        if c.seat.is_some() {
            self.send(id, &error(e::BAD_FRAME, "Already in a room."));
            return Ok(());
        }
        let (challenge, blocked) = (c.challenge, self.addrs.get_mut(&c.ip).is_some_and(|a| a.code_fails.count(now, CODE_FAIL_TIME) >= CODE_FAILS_PER_ADDR));
        let proved = |r: &Room| !blocked && auth::equal(&j.proof, &auth::join_proof(&r.spec.join_key, &challenge, id, j.room));
        let refusal = match self.rooms.get(&j.room) {
            None => Some((e::NO_ROOM, "That room does not exist any more.")),
            // a room with a code: the proof is checked before anything else about the room is told
            Some(r) if r.has_code() && !proved(r) => return self.wrong_code(id, now),
            Some(r) if r.rejected.contains(&id) => Some((e::REJECTED, "The host turned you away from this room.")),
            Some(r) if r.full() => Some((e::FULL, "That room is full.")),
            Some(r) if r.spec.game.build != j.game.build => Some((e::BUILD, "That room runs another game version.")),
            Some(r) if r.spec.game.mods != j.game.mods => Some((e::MODS, "That room has other gameplay mods.")),
            Some(r) if r.spec.comm_version != j.comm_version => Some((e::COMM_VERSION, "That room runs another communication version.")),
            Some(r) if !auth::equal(&r.spec.pass, &j.pass) => Some((e::PASSWORD, "Wrong room passphrase.")),
            Some(_) => None,
        };
        if let Some((code, text)) = refusal {
            self.send(id, &error(code, text));
            return Ok(());
        }
        let members = &self.rooms[&j.room].members;
        let n = (2..=wire::MAX_NODES).find(|n| !members.contains_key(n)).unwrap(); // not full, so one is free
        self.seat(id, j.room, n, j.nick);
        Ok(())
    }

    fn wrong_code(&mut self, id: u32, now: Instant) -> Done {
        let c = self.clients.get_mut(&id).unwrap();
        c.code_fails += 1;
        let from_addr = self.addrs.get_mut(&c.ip).map_or(0, |a| a.code_fails.add(1, now, CODE_FAIL_TIME));
        if c.code_fails < CODE_FAILS_PER_CLIENT && from_addr < CODE_FAILS_PER_ADDR {
            self.send(id, &error(e::ROOM_CODE, "Wrong room code."));
            return Ok(());
        }
        self.stats.refused += 1;
        self.send(id, &error(e::RATE, "Too many wrong room codes. Try again in a few minutes."));
        Err("too many wrong room codes".into())
    }

    fn advertise(&mut self, id: u32, p: &[u8]) -> Done {
        let mut i = In(p);
        let (Some(adv), Some(())) = (i.blob().filter(|b| b.len() <= wire::MAX_ADVERTISE), i.end()) else { return self.bad(id, t::ADVERTISE) };
        if let Some(room) = self.hosted(id) {
            self.rooms.get_mut(&room).unwrap().spec.adv = adv.to_vec();
            self.push_state(room);
        }
        Ok(())
    }

    fn reject(&mut self, id: u32, p: &[u8]) -> Done {
        let mut i = In(p);
        let (Some(ip), Some(())) = (i.u32(), i.end()) else { return self.bad(id, t::REJECT) };
        let Some(room) = self.hosted(id) else { return Ok(()) };
        let r = self.rooms.get_mut(&room).unwrap();
        let guest = r.members.iter().find(|(n, _)| **n != 1 && vip(room, **n) == ip).map(|(_, guest)| *guest);
        if let Some(guest) = guest {
            r.rejected.insert(guest);
            self.leave(guest);
            self.send(guest, &Out::frame(t::LEFT).u16(left::REJECTED).finish());
        }
        Ok(())
    }

    /// The room `id` hosts; else it is told that only a host can do this.
    fn hosted(&mut self, id: u32) -> Option<u32> {
        match self.clients[&id].seat {
            Some((room, 1)) => Some(room),
            _ => {
                self.send(id, &error(e::NOT_HOST, "Only the host can do that."));
                None
            }
        }
    }

    // ---- rooms -------------------------------------------------------------------------------------------------------------------------

    fn info(&self, id: u32, r: &Room) -> Vec<u8> {
        wire::room_info(id, &r.spec, r.has_code(), r.members.iter().map(|(n, c)| (*n, self.clients[c].nick.as_str())))
    }

    fn push_state(&mut self, room: u32) {
        let Some(r) = self.rooms.get(&room) else { return };
        let f = Out::frame(t::ROOM_STATE).raw(&self.info(room, r)).finish();
        for id in r.members.values() {
            self.clients.get_mut(id).unwrap().push(&f);
        }
    }

    /// `id` is member `n` of `room` now: JOINED, the UDP offer, and the new room state for everyone.
    fn seat(&mut self, id: u32, room: u32, n: u8, nick: String) {
        let r = self.rooms.get_mut(&room).unwrap();
        r.members.insert(n, id);
        r.seats += 1;
        let joined = Out::frame(t::JOINED).u32(room).u32(vip(room, n)).u8(n - 1).u32(r.seats).raw(&r.salt).finish();
        let c = self.clients.get_mut(&id).unwrap();
        c.seat = Some((room, n));
        c.nick = nick;
        c.push(&joined);
        let port = self.udp.as_ref().and_then(|s| s.local_addr().ok()).map(|a| a.port());
        let token = random().map(u64::from_le_bytes).filter(|t| *t != 0 && !self.tokens.contains_key(t));
        if let (Some(port), Some(token)) = (port, token) {
            self.tokens.insert(token, id);
            c.token = token;
            c.push(&Out::frame(t::UDP_OFFER).u64(token).u16(port).finish());
        }
        self.push_state(room);
    }

    /// Takes `id` out of its seat and off UDP; None: it had none.
    fn unseat(&mut self, id: u32) -> Option<(u32, u8)> {
        let c = self.clients.get_mut(&id)?;
        self.tokens.remove(&std::mem::take(&mut c.token));
        c.udp = None;
        c.udp_on = false;
        c.seat.take()
    }

    /// `id` leaves its room, if it is in one: the others get the new state, or, when it is the host, LEFT, and the room is gone.
    fn leave(&mut self, id: u32) -> bool {
        let Some((room, n)) = self.unseat(id) else { return false };
        if n != 1 {
            self.rooms.get_mut(&room).unwrap().members.remove(&n);
            self.push_state(room);
            return true;
        }
        let r = self.rooms.remove(&room).unwrap();
        for guest in r.members.values().filter(|g| **g != id) {
            self.unseat(*guest);
            self.send(*guest, &Out::frame(t::LEFT).u16(left::HOST_CLOSED).finish());
        }
        self.log(&format!("room {} closed", room));
        true
    }

    // ---- game datagrams ------------------------------------------------------------------------------------------------------------------

    /// To every other member for the room's .255, to one member for its address; anything else is dropped.
    fn route(&mut self, id: u32, d: Datagram) {
        let Some((room, n)) = self.clients[&id].seat else { return };
        let Some(r) = self.rooms.get(&room) else { return };
        let all = d.dst_ip == vip(room, 255);
        let (mut packet, mut frame) = (Vec::new(), Vec::new()); // built when the first receiver needs it
        for to in r.members.iter().filter(|(m, _)| **m != n && (all || vip(room, **m) == d.dst_ip)).map(|(_, to)| to) {
            let c = self.clients.get_mut(to).unwrap();
            let head = |o: Out| o.u32(vip(room, n)).u16(d.src_port).u32(d.dst_ip).u16(d.dst_port);
            match (&self.udp, c.udp) {
                (Some(sock), Some(at)) if c.udp_on && wire::UDP_SDATA_HEAD + d.data.len() <= wire::UDP_MAX => {
                    if packet.is_empty() {
                        packet = head(Out::default().u8(u::SDATA).u64(0)).raw(d.data).0;
                    }
                    packet[1..wire::UDP_HEAD].copy_from_slice(&c.token.to_le_bytes());
                    // a packet the socket does not take is a lost datagram
                    if sock.send_to(&packet, at).is_ok() {
                        self.stats.udp_bytes += packet.len() as u64;
                    }
                }
                _ => {
                    if frame.is_empty() {
                        frame = head(Out::frame(t::SDATAGRAM)).blob(d.data).finish();
                    }
                    c.push(&frame);
                }
            }
        }
    }

    /// One UDP packet. Without a token of a client at the same IP address, or over its rate, it is dropped without an answer; the one
    /// answer there is (ACK to a HELLO) is as long as what it answers.
    pub fn packet(&mut self, b: &[u8], from: SocketAddrV4, now: Instant) {
        let mut i = In(b);
        let Some((kind, token)) = i.u8().zip(i.u64()) else { return };
        let Some(&id) = self.tokens.get(&token) else { return };
        let c = self.clients.get_mut(&id).unwrap();
        if c.ip != *from.ip() || c.packets.add(1, now, SECOND) > PACKETS_PER_S {
            return;
        }
        if kind == u::HELLO && i.end().is_some() {
            c.udp = Some(from); // wherever the latest one came from: a NAT may move it
            if let Some(s) = &self.udp {
                let _ = s.send_to(&Out::default().u8(u::ACK).u64(token).0, from); // lost: the client asks again
            }
        } else if kind == u::DATA && c.udp == Some(from) && c.bytes.add(b.len() as u32, now, SECOND) <= BYTES_PER_S {
            let Some((src_port, dst_ip, dst_port)) = Datagram::read_head(&mut i) else { return };
            self.route(id, Datagram { src_port, dst_ip, dst_port, data: i.0 });
        }
    }
}
