# pokopia-relay

The Link Play relay: the meeting point for internet play (protocol and limits in `RELAY_PROTOCOL.md`). One crate, used two ways:

- by the launcher (`launcher/app`): the relay on the Play together page, and `PKPal --host`;
- as the standalone `pokopia-relay` binary, for a server. No window, no WebView, only the standard library and `serde`.

Both take the same options (`src/cli.rs`): `pokopia-relay --help`.

## Running it on a Linux server

Build it on the server itself (any architecture Rust supports):

    curl -sSf https://sh.rustup.rs | sh -s -- -y --profile minimal
    # copy this folder over (Cargo.toml, Cargo.lock, src/), then in it:
    cargo build --release --locked
    sudo install -m 755 target/release/pokopia-relay /usr/local/bin/pokopia-relay

Run it as a service under its own user (`sudo useradd --system --no-create-home --shell /usr/sbin/nologin pokopia-relay`), in
`/etc/systemd/system/pokopia-relay.service`:

    [Unit]
    Description=Link Play relay
    After=network-online.target
    Wants=network-online.target

    [Service]
    User=pokopia-relay
    ExecStart=/usr/local/bin/pokopia-relay --rooms 500 --links 4000 --stats 300
    Restart=always
    RestartSec=2
    LimitNOFILE=65536
    TasksMax=infinity
    NoNewPrivileges=yes
    ProtectSystem=strict
    ProtectHome=yes
    PrivateTmp=yes

    [Install]
    WantedBy=multi-user.target

then `sudo systemctl daemon-reload && sudo systemctl enable --now pokopia-relay`. Logs (one counters line every `--stats` seconds,
with the connections, rooms, players, room lists served and bytes carried): `journalctl -u pokopia-relay`. Rooms and refused connections
are logged with an IP address, never with a player's name.

Rooms opened with no room code are listed: anyone who can reach the relay can see them in the game's Visit a Friend list. `--password
<text>` keeps strangers out: every player then sets that password too. (It is visible to other users of the server in the list of
running programs.)

`--rooms` (64), `--links` (256 connections) and `--per-ip` (24 connections from one address) set the limits. An option this relay does
not have, from an older service file, is named in the log and ignored.

Open **TCP and UDP 47610** in every firewall in front of it: the cloud provider's (security list / security group) and the
server's own (`iptables`/`ufw`; Ubuntu images on some clouds reject everything but SSH by default).

Updating: copy the new source, build, `sudo install ...` again, `sudo systemctl restart pokopia-relay`. A restart drops the rooms that are
open; players start Link Play again. The relay and the games must speak the same protocol version: another one is refused with "Update
needed".

No relay address is built in. Everyone who plays through your relay types its address (IPv4 and port, for example `192.0.2.10:47610`) on
the launcher's Link Play page, or in the Android app under Settings, Link Play.
