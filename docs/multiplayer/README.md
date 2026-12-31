# Multiplayer (Link Play) — experimental

The game's **Link Play** (local wireless, several players on one island) between PCs, handhelds, phones and consoles.

**New to Link Play? Start with the [Link Play guide](../link-play.md):** the few steps to play together. This page is the full reference.

## Before you start

- **Everyone needs a release with the same Link Play**: Recompia speaks another
  protocol and cannot join.
- Everyone needs the same game version.
- **Each player needs their own save.** The host refuses a visitor whose save it already has (error 9005, "Communication error"):
  two copies of one save cannot play together. Every save of an early build had the same player id, so every visit failed with
  9005; the game now repairs such a save by itself at start (a copy is kept in `uuid-backup\` in the save folder).
- Every PKPal player needs the same **Visitors can build everywhere** setting, or the visit is refused. With consoles, turn it on:
  PKP2NX always has it on.

## Setting it up

Use the launcher's **Play together** page, or **Settings**, **Link Play** in the Android app. It writes the `[net]` and `[pkp]` keys in `pkp.ini`
for you; changes apply the next time the game starts. Pick one:

| Choice | What it does |
|---|---|
| Off | No Link Play. |
| Home network | The default. Hosts and visitors on one network find each other. |
| Internet | Play over the internet: through a relay that you or a friend runs, or straight to the host. |

The page shows the menu path to take in the game: the PC in your first house -> Link Play (unlocked after Environment Level 2 in Withered
Wasteland) -> **Local connection**. **Online connection** is Nintendo's own service and does not work here. The host picks **Invite Others to
Visit**, the others **Visit a Friend**.

## Home network

Nothing to type. The host answers searches on port 11452, and the visitors join it there. The game's own traffic then goes straight
between the devices. The format is `ldn_mitm`'s, so other devices that use it can be in the same list.

It needs one network whose devices reach each other. Many cafes, hotels and guest networks keep them apart ("client isolation"), and a
tailnet carries no broadcast: use **Internet** there, with a relay or with the host's address.

## Internet

Everyone types the address of the same relay, or the host's own. No relay is built in. Two ways; both need one change on the router of the
player who hosts (a port forward).

**Way A: a relay.** Every room on it shows up in **Visit a Friend** for every player with the same release and the same **Visitors can
build everywhere** switch. Only whoever runs the relay forwards a port. The host can run it:

1. Host: on the router, forward port **47610**, TCP and UDP, to the host's PC. (Search your router's model and "port forwarding" for the
   steps.)
2. Host: under **Internet** pick **Host** and start the relay. Keep the launcher open while you play: the relay stops
   when it closes.
3. Host: under **Share with visitors** the page shows the address to give out, for example `203.0.113.5:47610`.
4. Visitor: under **Internet** pick **Visit**, leave **Through a relay** on and type the address.
5. Everyone presses **Play** and goes in the game as above.

A relay elsewhere works the same way: everyone types its address. `PKPal --host` runs one on a server, and so does the standalone
program (`launcher/relay/README.md`).

**Way B: no relay.** The game on the host's device takes the connections itself.

1. Host: on the router, forward port **39660**, TCP and UDP, to the host's PC.
2. Host: under **Internet** pick **Host** and turn off **Through a relay**. Send your friend the address under **Share with visitors** (for
   example `203.0.113.5:39660`).
3. Visitor: under **Internet** pick **Visit**, turn off **Through a relay** and type the address. In the Android app, type it with its port.
4. Everyone presses **Play** and goes in the game as above.

**A private room:** when you host, the game asks "Would you like to set a Link Code?". Say yes and give the code to your friends: the room
still shows up in the list, but only players who type the Link Code can join. The game checks the code itself, as on a console.

**What others can see:** nothing is encrypted. Whoever runs the relay can read the game's traffic and could change it. Without a relay the
host and the visitors see each other's IP address. [PRIVACY.md](../../PRIVACY.md) has the details.

## Ports and firewall

| Port | Who | What |
|---|---|---|
| 11452 TCP + UDP | every device on the home network | Finding and joining a host. The game's own UDP traffic comes on top. |
| 39660 TCP + UDP | an internet host without a relay | Visitors connect here. |
| 47610 TCP + UDP | the relay | Internet play through a relay. Without UDP it works over TCP, with more stalls on a bad line. |

- The first time you host, Windows Firewall may ask about pkp.exe (and about the launcher, when it runs the relay): allow it on **private**
  networks. If nobody finds you, check that your network is set to Private (Settings, Network & internet, your connection, Network profile
  type) and that pkp.exe is allowed.

## Common problems

- **The host is not found on the home network:** did the host pick **Invite Others to Visit** first? Do both have **Home network**? Then
  check the firewall. On Wi-Fi that keeps devices apart nothing works: use **Internet**.
- **Refused:** not the same game version, not the same **Visitors can build everywhere** switch, or a relay of an older release.
- **The internet host cannot be reached:** check the forward with a port-check website while the relay (Way A) or the game (Way B) runs on
  the host. If the port shows closed, the router forward or the firewall is the problem. Some internet providers (CGNAT, many mobile and
  some fibre connections) do not allow forwarding at all; then the other player hosts, or the host asks the provider for a public IPv4
  address. Never send `127.0.0.1` or an address starting with `192.168.`, `10.` or `172.`: those only work at home.
- **Error 9005:** both players have the same player id: two copies of one save. A copied save needs a new game.
- Changes on the Play together page apply the next time the game starts.
- Still stuck: open an issue with every player's `pkp.log`.
