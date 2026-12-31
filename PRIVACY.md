# Privacy

This page says what PKPal (the launcher, the Android app and the game they run) sends over the internet, to whom, and how to stop it. It is written
from the code in this repository. PKPal is based on Recompia, the old upstream project; no connection goes to a server of that
project. Playing over the internet uses only the server addresses you type yourself.

In short:

- Set up downloads nothing: the compiler, Python and the shader translator are in the package.
- There is no PKPal account. Your saves, settings and profiles stay on your device. Nothing uploads them.
- There is no telemetry, no analytics and no crash-report upload. A crash report is a text file on your device (`pkp_crash.txt`) that you
  choose to share or not.
- Some features talk to a server because they cannot work without one. All of them are off until you turn them on or start them.
  Nothing goes online by itself: also the check for updates at start is off until you switch it on.
- Every connection reveals your IP address to the server at the other end. That is how the internet works, and it is listed below
  where it matters.

Questions about privacy: the repository owner (jerbanpls on GitHub).

## Connections at a glance

| What | Goes to | Runs | Turn it off |
|---|---|---|---|
| Update check | GitHub (this repository's release list) | When you press Look for a new version now; at launcher start only if you switch that on (off by default) | Settings, the check for updates at start |
| Update download | GitHub | Only when you press Update | Do not press it |
| Android app update check | GitHub (this repository's release list) | When you press Check now; when the app opens (at most every 6 hours) only if you switch that on (off by default) | Settings > Updates, Check for updates automatically |
| Link Play, home network | Other devices on your network, Switch consoles included | Only when you host or visit in the game; the default | Play together, Off |
| Link Play, internet | The relay or the host whose address you typed | Only after you pick Internet on the Play together page, and host or visit | Pick Home network or Off there |
| Cloud Islands (experimental) | The server whose address you typed | Off by default, and off while no address is typed | Play together, Cloud Islands |

## Update check and update download (GitHub)

- What it is for: telling you a new release exists, and showing the release notes.
- When: when you press Check for updates. The launcher asks by itself, once per start, only if you switch that on in its Settings
  (`launcher.json` `update_check`, off by default). It asks GitHub for the list of releases of `jerbanpls/pkpal`, this repository.
- What is sent: an ordinary HTTPS request to `api.github.com` with the launcher's name and version as the user agent. Nothing about
  you, your PC or your save. GitHub sees your IP address, as it does for any visit to its site.
- Who runs it: GitHub (Microsoft).
- Download: pressing Update downloads the release package and its checksum file from that repository's GitHub release page. The package
  is checked against the checksum before anything is replaced. A check that finds a newer version also reads that release's
  `SHA256SUMS.txt`.
- Kept: GitHub's own logs are governed by GitHub's privacy statement.
- Logs for a bug report are written to a zip on your PC and sent nowhere.
- Turn it off: it is off until you switch it on, and the same switch turns it off again. The buttons still ask when you press them.
- Android app: when you press Check now in **Settings > Updates**, the app asks `api.github.com` for the release list of
  `jerbanpls/pkpal` (this repository, `update/Releases.kt`) with `PKPal-Android` and its version as the user agent, and keeps the
  release it offers in its own storage. It asks by itself, when it opens and at most every 6 hours, only if you switch on Check for
  updates automatically there (off by default). Pressing Update downloads the APK and SHA256SUMS.txt from the release page and checks the APK before Android installs
  it (`update/Updater.kt`).

## Link Play (playing together)

Link Play only starts when you choose Invite Others to Visit or Visit a Friend in the game.

### Home network (the default)

- What it is for: playing with people on your local network: other devices with PKPal, and consoles that use `ldn_mitm`.
- When: from the moment you choose Invite Others to Visit or Visit a Friend, until you leave Link Play. Playing alone opens nothing.
- What happens: hosting opens a listening port on your device (TCP and UDP 11452) and answers searches from your local network. Visiting
  sends a search to your local network's broadcast address on UDP 11452 and joins the host over TCP 11452. The game's own play traffic
  then goes straight between the devices. On Android the app holds a Wi-Fi multicast lock while the game runs with this choice, so the
  phone receives those searches. Addresses outside your private networks are refused. Nothing is sent to the internet.
- What other players learn: what the game puts into a local wireless session (the player's name and the game's own session data), your
  device's address on your local network, that your device runs PKPal, and whether Visitors can build everywhere is on. All of it goes to
  the players on your network, and any device there can ask for the room while you host. Nothing is encrypted by this format.
- Turn it off: Play together page, Off.

### Internet

- What it is for: playing with people who are not on your network, through a relay or straight to the host's address.
- Where: the relay or the host whose address you type on the Play together page (on Android in Settings, Link Play). There is no built-in
  address: a relay is a program that you or a friend runs (`launcher/relay`, or the launcher's own relay on your PC). While the address is empty,
  Internet is not saved.
- When: only after you choose Internet and then host or visit in the game. That choice stays until you change it.
- What the relay sees:
  - when your game connects: your IP address and port, the version stamp of your copy of the game program, the relay's password if you
    typed one, and, if you use a room code, a room ID made from it. The room code itself is never sent.
  - when you look for rooms: the game build ID and a fingerprint of your gameplay mods. No name.
  - when you host or join a room: **your player name**, the same build ID and fingerprint, the game's own room settings and room
    description (what Visit a Friend shows), and a shortened hash of the game's Link Code. A short Link Code can be guessed from its hash.
  - while you play: every game packet of the room. In a room with a room code the players' games check that no packet was changed or
    repeated, but nothing is encrypted: whoever runs the relay, or a network on the way, can read it.
- Hosting without a relay (Through a relay off): the game on the host's device is the relay. Visitors connect to it at the address you
  give them, TCP and UDP port 39660, so they see your IP address and you see theirs. It writes the players' names and IP addresses to
  the host's own log file. While a game is set up this way, looking for a room also sends a search on the local network (UDP 39660), and
  a host answers it with the player's name.
- What others get from the relay: in a room without a room code, anyone who can reach the relay sees the room in the list, with the names
  of the players in it and the game's room description. In a room with a room code, only players with that code do. The relay never gives
  your IP address to other players.
- What the relay program keeps: all of the above in memory only, a player's part until that player disconnects. Per IP address it counts
  new connections, room lists and wrong room codes, and forgets them at most 10 minutes after the last connection from it closed. No game
  packet is stored.
- What the relay program writes to its log (`launcher/relay/src/hub.rs`, `server.rs`): the number of a room that opens, its host's IP
  address and whether it has a room code; the number of a room that closes; the IP address of a connection the relay itself ends, and why;
  and a counters line (connections, rooms, players, lists, refusals, bytes). Never a player name, a room code, a password or anything of
  the game. It writes the log to standard output; how long it is kept is decided by the server's log settings. What a relay really runs
  and keeps is up to whoever runs it, not this repository.
- Other players: in a session, the players you play with see your player name and the game's own session data. Without a relay the host
  and the visitors also see each other's IP addresses.
- Turn it off: Play together page, choose Home network or Off.

## Cloud Islands (experimental, off by default)

- What it is for: the game's Cloud Islands, on a server that you or a friend runs.
- When: only when you switch Cloud Islands on and type the address of the server (off by default). While it is off or the address is empty,
  the game is pointed at no server.
- Where: the server you typed (pkp.ini `[net] cloud_server`). There is no built-in address and no PKPal server. On Android, it is the one typed
  in Settings, Home Cloud Islands server.
- What is sent: the game's online traffic, to that server, which sees your IP address and your player name. The island file goes to the server's
  storage port (`cloud_storage_port`, 8080 by default) over plain HTTP, so it is not encrypted on the way. The game trusts the server by the
  certificate file you name (`cloud_ca`); no certificate is built in.
- Other players: on an island the game also sends data straight to the other players' devices, so you see each other's IP addresses.
- Turn it off: switch Cloud Islands off (on Android, empty the server address).

## The game itself

- The game is told that it has an internet connection so events that need one can start (`online_events`, on by default). Nothing is
  sent: the game's own online services still fail, and the clock is not changed.
- Achievements are read from your save on your device and kept in `achievements.ini` beside it. Nothing about them is sent.
- The game and the launcher keep your saves, settings, profiles, shader caches and logs on your device. The launcher's own settings
  are in its settings folder.

## Your choices and contact

Every setting named above is in the launcher or the Android app, or in the game's own Settings. PKPal's owner runs no server
for players and holds nothing about you. To report a privacy problem, contact the repository owner (jerbanpls on GitHub). For a relay or a
Cloud Islands server, contact whoever runs it; for GitHub, contact GitHub.

This page changes when the software does. Its history is in the repository.
