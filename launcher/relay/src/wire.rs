// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
//! The relay protocol v4 wire format (RELAY_PROTOCOL.md): frames `u32 len, u8 type, payload` over TCP and packets `u8 type, u64 token, ...` over
//! UDP, little-endian. The players' side, and the relay inside a hosting game, is runtime/src/net/relay_wire.h; tests/v4-vectors.txt holds
//! both to the same bytes.

pub const VERSION: u8 = 4;
pub const MAX_FRAME: usize = 8192;
/// Behind the payload of a datagram in a room with a code: the players' counter and tag. The relay carries it and cannot check it.
pub const TRAILER: usize = 24;
pub const MAX_DATA: usize = 4096 + TRAILER;
pub const MAX_NODES: u8 = 8;
pub const MAX_NICK: usize = 32;
pub const MAX_ADVERTISE: usize = 384;
/// Rooms in one answer to SCAN.
pub const MAX_LISTED: usize = 64;
/// The longest UDP packet: no IP fragments on any usual path. A longer datagram goes as a TCP frame.
pub const UDP_MAX: usize = 1200;
pub const UDP_HEAD: usize = 9;
pub const UDP_SDATA_HEAD: usize = UDP_HEAD + 12;

/// Frame types: a player's, then the relay's.
pub mod t {
    pub const HELLO: u8 = 0x01;
    pub const SCAN: u8 = 0x02;
    pub const CREATE: u8 = 0x03;
    pub const JOIN: u8 = 0x04;
    pub const LEAVE: u8 = 0x05;
    pub const ADVERTISE: u8 = 0x06;
    pub const REJECT: u8 = 0x07;
    pub const DATAGRAM: u8 = 0x08;
    pub const PING: u8 = 0x09;
    pub const UDP_MODE: u8 = 0x0A;
    pub const WELCOME: u8 = 0x81;
    pub const ERROR: u8 = 0x82;
    pub const ROOM_LIST: u8 = 0x83;
    pub const JOINED: u8 = 0x84;
    pub const ROOM_STATE: u8 = 0x85;
    pub const SDATAGRAM: u8 = 0x86;
    pub const LEFT: u8 = 0x87;
    pub const PONG: u8 = 0x88;
    pub const UDP_OFFER: u8 = 0x89;
}

/// UDP packet types.
pub mod u {
    pub const HELLO: u8 = 0x01;
    pub const DATA: u8 = 0x08;
    pub const ACK: u8 = 0x81;
    pub const SDATA: u8 = 0x86;
}

/// ERROR codes.
pub mod e {
    pub const VERSION: u16 = 1;
    pub const BUILD: u16 = 2;
    pub const PASSWORD: u16 = 3;
    pub const FULL: u16 = 4;
    pub const NO_ROOM: u16 = 5;
    pub const COMM_VERSION: u16 = 6;
    pub const NOT_HOST: u16 = 7;
    pub const REJECTED: u16 = 8;
    pub const RATE: u16 = 9;
    pub const BAD_FRAME: u16 = 10;
    pub const ROOM_CODE: u16 = 11;
    pub const MODS: u16 = 12;
}

/// LEFT reasons.
pub mod left {
    pub const YOU_LEFT: u16 = 0;
    pub const HOST_CLOSED: u16 = 1;
    pub const REJECTED: u16 = 2;
    pub const SHUTDOWN: u16 = 3;
}

/// Builds a frame, or (with no type) a piece of one.
#[derive(Default)]
pub struct Out(pub Vec<u8>);

impl Out {
    pub fn frame(kind: u8) -> Out {
        Out(vec![0, 0, 0, 0, kind])
    }
    pub fn u8(mut self, v: u8) -> Out {
        self.0.push(v);
        self
    }
    pub fn u16(self, v: u16) -> Out {
        self.raw(&v.to_le_bytes())
    }
    pub fn u32(self, v: u32) -> Out {
        self.raw(&v.to_le_bytes())
    }
    pub fn u64(self, v: u64) -> Out {
        self.raw(&v.to_le_bytes())
    }
    pub fn raw(mut self, b: &[u8]) -> Out {
        self.0.extend_from_slice(b);
        self
    }
    /// At most 255 bytes, which every caller keeps to.
    pub fn str(self, s: &str) -> Out {
        self.u8(s.len() as u8).raw(s.as_bytes())
    }
    pub fn blob(self, b: &[u8]) -> Out {
        self.u16(b.len() as u16).raw(b)
    }
    pub fn finish(mut self) -> Vec<u8> {
        let n = self.0.len() as u32 - 4;
        self.0[..4].copy_from_slice(&n.to_le_bytes());
        self.0
    }
}

/// Reads a payload; None once it is too short.
pub struct In<'a>(pub &'a [u8]);

impl<'a> In<'a> {
    pub fn take(&mut self, n: usize) -> Option<&'a [u8]> {
        let (a, b) = self.0.split_at_checked(n)?;
        self.0 = b;
        Some(a)
    }
    pub fn arr<const N: usize>(&mut self) -> Option<[u8; N]> {
        self.take(N)?.try_into().ok()
    }
    pub fn u8(&mut self) -> Option<u8> {
        self.arr().map(|[b]| b)
    }
    pub fn u16(&mut self) -> Option<u16> {
        self.arr().map(u16::from_le_bytes)
    }
    pub fn u32(&mut self) -> Option<u32> {
        self.arr().map(u32::from_le_bytes)
    }
    pub fn u64(&mut self) -> Option<u64> {
        self.arr().map(u64::from_le_bytes)
    }
    pub fn str(&mut self) -> Option<&'a [u8]> {
        let n = self.u8()?;
        self.take(n.into())
    }
    pub fn blob(&mut self) -> Option<&'a [u8]> {
        let n = self.u16()?;
        self.take(n.into())
    }
    /// The payload is used up: trailing bytes make a frame malformed.
    pub fn end(&self) -> Option<()> {
        self.0.is_empty().then_some(())
    }
}

/// The game a player runs: only rooms of the same one are listed to it.
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub struct Game {
    pub build: [u8; 16],
    pub mods: [u8; 8],
}

impl Game {
    pub fn read(i: &mut In) -> Option<Game> {
        Some(Game { build: i.arr()?, mods: i.arr()? })
    }
}

/// CREATE. The room has a code when its host's HELLO named a room id.
#[derive(Clone, PartialEq, Eq, Debug)]
pub struct Create {
    pub comm_id: u64,
    pub scene: u16,
    pub comm_version: u16,
    pub max: u8,
    pub security: u8,
    pub pass: [u8; 16],
    pub game: Game,
    pub join_key: [u8; 16],
    pub nick: String,
    pub adv: Vec<u8>,
}

impl Create {
    pub fn read(p: &[u8]) -> Option<Create> {
        let mut i = In(p);
        let c = Create {
            comm_id: i.u64()?,
            scene: i.u16()?,
            comm_version: i.u16()?,
            max: i.u8()?,
            security: i.u8()?,
            pass: i.arr()?,
            game: Game::read(&mut i)?,
            join_key: i.arr()?,
            nick: nickname(i.str()?)?,
            adv: i.blob()?.to_vec(),
        };
        i.end()?;
        ((1..=MAX_NODES).contains(&c.max) && c.adv.len() <= MAX_ADVERTISE).then_some(c)
    }
}

pub struct Join {
    pub room: u32,
    pub comm_version: u16,
    pub pass: [u8; 16],
    pub game: Game,
    pub proof: [u8; 16],
    pub nick: String,
}

impl Join {
    pub fn read(p: &[u8]) -> Option<Join> {
        let mut i = In(p);
        let j = Join {
            room: i.u32()?,
            comm_version: i.u16()?,
            pass: i.arr()?,
            game: Game::read(&mut i)?,
            proof: i.arr()?,
            nick: nickname(i.str()?)?,
        };
        i.end().map(|_| j)
    }
}

/// A nickname as the others see it: no control characters, never empty. None: too long.
fn nickname(b: &[u8]) -> Option<String> {
    if b.len() > MAX_NICK {
        return None;
    }
    let mut s: String = String::from_utf8_lossy(b).chars().filter(|c| !c.is_control()).collect();
    while s.len() > MAX_NICK {
        s.pop(); // broken UTF-8 grew
    }
    Some(if s.is_empty() { "Player".into() } else { s })
}

/// Room `id`'s third address octet.
fn octet(id: u32) -> u8 {
    ((id - 1) % 254 + 1) as u8
}

/// The address of member `n` of room `id`, 169.254.R.n in host order.
pub fn vip(id: u32, n: u8) -> u32 {
    u32::from_be_bytes([169, 254, octet(id), n])
}

/// ROOM_INFO of room `id`; `nodes`: host octet and nickname, the host (1) first.
pub fn room_info<'a>(id: u32, c: &Create, has_code: bool, nodes: impl ExactSizeIterator<Item = (u8, &'a str)>) -> Vec<u8> {
    let mac = (0xA9FE ^ ((id - 1) / 254) as u16).to_be_bytes();
    let mut o = Out::default().u32(id).u64(c.comm_id).u16(c.scene).u16(c.comm_version).u8(c.max).u8(c.security).u8(has_code.into());
    o = o.raw(&c.game.build).raw(&c.game.mods).u8(nodes.len() as u8);
    for (n, nick) in nodes {
        o = o.u8(n - 1).u32(vip(id, n)).raw(&[2, 0, mac[0], mac[1], octet(id), n]).str(nick);
    }
    o.blob(&c.adv).0
}

pub fn error(code: u16, text: &str) -> Vec<u8> {
    Out::frame(t::ERROR).u16(code).str(text).finish()
}
