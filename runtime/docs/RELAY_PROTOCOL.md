# Link Play relay protocol, version 4

What a game and a relay say to each other. A relay is the hosting game itself (`runtime/src/net/relay_server.cpp`, port 39660) or the relay
program of the launcher and of servers (`launcher/relay`, port 47610). The client is `runtime/src/net/relay_client.cpp`. TCP carries
everything; UDP on the same port carries game datagrams when it gets through. `launcher/relay/tests/v4-vectors.txt` holds both sides to the
same bytes.

## How a visitor finds a room
| Way | Steps |
|---|---|
| Same network | The game broadcasts the discovery request on UDP 39660; every hosting game answers; the game asks each for its rooms. |
| By the host's address (`[net] server = 203.0.113.5`) | Connects to the hosting game; its router forwards 39660 (TCP, UDP). No port typed: 39660. |
| By a relay's address (`server = 203.0.113.5:47610`) | Connects to the relay. SCAN lists the open rooms: this is the room list for internet play. The port must be typed. |
| By room code (`room_code = XXXX-...`, on top of any of the above) | SCAN also lists the rooms with that code, which nobody else sees. |

There are no short invite codes: the relay's address and, for a private room, the room code are all a friend needs.

## Frames
`u32 length` (of what follows, 1 to 8192), `u8 type`, payload. Little-endian. `str` = `u8 length` + UTF-8. `blob` = `u16 length` + bytes. bN = N
bytes. A frame with bytes missing or left over is malformed. Sizes below are of the payload, without strings' and blobs' contents.

`GAME_ID` (24) = b16 build (first half of the main module's build id), b8 mods. mods = first 8 bytes of SHA-256("pkpal mods v1" + the name of
the gameplay mod every player must share, today "Interact everywhere": the page's "Visitors can build everywhere"), zeros when it is off.

`ROOM_INFO` (46, + 12 for each player) = u32 room, u64 communication id, u16 scene, s16 communication version, u8 most players, u8 security
mode, u8 flags (bit 0: has a code), GAME_ID, u8 players, players x { u8 node, u32 address, b6 MAC, str name }, blob advertise data.

| Game to relay | Type | Size | Payload | Answer |
|---|---|---|---|---|
| HELLO | 01 | 20 | u8 version = 4, u8 0, str build stamp, str password, b16 room id (zeros: no code) | WELCOME |
| SCAN | 02 | 34 | u64 communication id (0: any), u16 scene (FFFF: any), GAME_ID | ROOM_LIST, one or more |
| CREATE | 03 | 73 | u64 communication id, u16 scene, s16 version, u8 most players (1 to 8), u8 security mode, b16 passphrase hash, GAME_ID, b16 join key (zeros: no code), str name, blob advertise data | JOINED, UDP_OFFER, ROOM_STATE |
| JOIN | 04 | 63 | u32 room, s16 version, b16 passphrase hash, GAME_ID, b16 proof (zeros: no code), str name | JOINED, UDP_OFFER, ROOM_STATE |
| LEAVE | 05 | 0 | | LEFT 0 |
| ADVERTISE | 06 | 2 | blob advertise data (host only) | ROOM_STATE to all |
| REJECT | 07 | 4 | u32 address (host only) | ROOM_STATE to all; LEFT 2 to that player |
| DATAGRAM | 08 | 10 | u16 from port, u32 to address, u16 to port, blob data | |
| PING | 09 | 4 | u32 any number | PONG |
| UDP_MODE | 0A | 1 | u8 1: send me datagrams over UDP, 0: over TCP | |

| Relay to game | Type | Size | Payload |
|---|---|---|---|
| WELCOME | 81 | 21 | u32 client, b16 challenge (random), str relay version with a random part that names this run |
| ERROR | 82 | 3 | u16 code, str text to show |
| ROOM_LIST | 83 | 4 | u8 more frames follow, u8 rooms here, u8 rooms of another build, u8 rooms with other mods, ROOM_INFO x rooms |
| JOINED | 84 | 29 | u32 room, u32 own address, u8 node, u32 seat, b16 salt (zeros in an open room) |
| ROOM_STATE | 85 | | ROOM_INFO: after every change of players or advertise data |
| DATAGRAM | 86 | 14 | u32 from address, u16 from port, u32 to address, u16 to port, blob data |
| LEFT | 87 | 2 | u16 reason: 0 you left, 1 the host closed the room, 2 the host turned you away, 3 the relay stops |
| PONG | 88 | 4 | the PING's number |
| UDP_OFFER | 89 | 10 | u64 token, u16 port |

Rooms: room I (1 to 65535, always the next free number) is 169.254.R.0/24 with R = (I - 1) mod 254 + 1. The host is .1 (node 0), visitors the
lowest free of .2 to .8. MAC = 02 00, u16 (A9FE xor (I - 1) / 254) high byte first, R, the last octet. A datagram to .255 goes to every other
player, one to a player's address to that player; the relay sets the sender's address. When the host goes, the room closes.

## Versions
The version is HELLO's first byte. Any other than 4 gets ERROR 1 ("Update needed: ...", saying which side is older), a log line at the relay,
and the connection closes. Versions 2 and 3 began with a 16-bit version, so their relays read this HELLO as "4" and answer with their own ERROR 1,
which has the same layout. The client logs "update needed". Relays before that family close the connection: it counts as no relay.

## Equal games
The relay compares GAME_ID. A room of another build or with other mods is never listed, only counted (the game logs the two numbers), and a
JOIN to one is refused (ERROR 2, 12). The session variant in the communication version (`services_api.h`) stays as a second check.

## Room codes
Standard parts only: SHA-256 (FIPS 180-4), HMAC (RFC 2104), HKDF (RFC 5869). `first16` = the first 16 bytes.

    room key  = 16 bytes from the code (lobby.h room_key). 80 random bits. Never sent.
    PRK       = HMAC(key "pkpal relay v4", room key)                      HKDF-Extract
    room id   = first16(HMAC(PRK, "room id" | 01))                        HKDF-Expand; to the relay in HELLO
    join key  = first16(HMAC(PRK, "join key" | 01))                       to the relay in CREATE
    proof     = first16(HMAC(join key, "join" | challenge | u32 client | u32 room))       in JOIN
    tag key   = HMAC(PRK, "datagram" | salt | 01)                         the players only
    tag       = first16(HMAC(tag key, u64 counter | u32 from | u16 from port | u32 to | u16 to port | data))

In a room with a code every datagram's data ends with `u64 counter, b16 tag` (24 bytes). A receiver drops one with no tag, a wrong tag or a
counter it has had (it remembers at least the newest 960 of each sender) and logs it. counter = seat << 32 | n, n from 1. A seat is given once in
a room, so a player who comes back starts above its old counters; the salt is new for every room, so nothing recorded in another room passes.
A proof is bound to one connection by its challenge, so a recorded one is refused.

What this gives: the relay, or someone on the way, cannot make or change a datagram the players accept, and cannot turn the code's room id
into the code. What it does not: nothing is encrypted; the players of a room share one key, so one of them could pose as another; a dishonest
relay could hand out an old salt and replay that old room; someone who reads the *host's* line to the relay sees the join key and can enter
the room as a listener, but its datagrams are dropped. The room messages are the relay's own word and carry no tag.

## UDP
After JOINED the relay offers a token. The game sends `01, u64 token` to the port every 100 ms for 3 s, then every 5 s (this also keeps a router's
port open). The relay answers `81, u64 token` and notes the address. The game then sends UDP_MODE 1. No answer for 15 s: UDP_MODE 0, TCP again.

| Packet | Size | Layout |
|---|---|---|
| game to relay | 17 + data | 08, u64 token, u16 from port, u32 to address, u16 to port, data |
| relay to game | 21 + data | 86, u64 token, u32 from address, u16 from port, u32 to address, u16 to port, data |

A packet over 1200 bytes goes as a TCP frame instead (no fragments). Packets with an unknown token or from another IP address than the token's TCP
connection are dropped without an answer.

Discovery (hosting games only, UDP 39660, private networks only): request 64 bytes `PKPDISC1`, b8 number, zeros; answer `PKPHOST1`, the number,
u16 TCP port, u8 open rooms, str host name. Unchanged from version 3, so old hosts are found and then say "update needed".

## Limits and time-outs
| | Hosting game | Relay program |
|---|---|---|
| Connections / from one address / new a second from one address | 32 / - / - | 256 / 24 / 10 (options) |
| Rooms / in one list | 64 / 64 | 64 / 64, the newest first (option) |
| Players in a room / name / advertise data / datagram | 8 / 32 B / 384 B / 4096 B | same |
| Frames, UDP packets a second from one player | 2000, 2000 | same, and 512 KiB |
| Room lists a minute for one address | - | 120 |
| Wrong room codes | 5 on a connection, 30 from an address in 10 minutes | same |
| HELLO within / silence allowed | 10 s / 15 s (games PING every 5 s) | same |
| A player that takes nothing in | 256 frames, 5 s | 1 MiB |
| The game waits for an answer / dials a failed relay again after | 5 s / 3 s | |

## Errors
| Code | Meaning | Connection |
|---|---|---|
| 1 | another protocol version: update needed | closes |
| 2, 12 | the room runs another game build, other gameplay mods | stays |
| 3 | wrong relay password; wrong passphrase of a room | closes; stays |
| 4 | the relay, its rooms or the room are full | closes for "relay full", else stays |
| 5, 6, 8 | no such room; another communication version; the host turned you away | stays |
| 7 | only the host can do that | stays |
| 9 | too many messages or wrong codes; too many lists | closes; stays |
| 10 | malformed message; already in a room | closes; stays |
| 11 | wrong room code (nothing else about the room is told) | stays |

## Never sent
The room code or its key; the game's passphrase (only the first 16 bytes of its SHA-256: a short one can be guessed from that); a player's name
before that player hosts or joins (it is the name the game itself puts in a local wireless session); an account, install or device id; save
data or files. What the relay sees and logs is in `PRIVACY.md`.
