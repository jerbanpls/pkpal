# Link Play guide

Play together: several players on one island, between PCs, handhelds and phones. This is the short guide. Relays of
your own, port forwarding and every detail are in the [full multiplayer page](multiplayer/README.md).

**On this page**

- [What you need](#what-you-need)
- [Play on your home network](#play-on-your-home-network)
- [Play with consoles](#play-with-consoles)
- [Play over the internet](#play-over-the-internet)
- [Make your room private](#make-your-room-private)
- [Where it is in the game](#where-it-is-in-the-game)
- [Options everyone must share](#options-everyone-must-share)
- [When it does not work](#when-it-does-not-work)

## What you need

- **The same release for everyone.** Update every device first. Players on different releases do not see each other.
- **Your own save.** Every player plays their own save. A copy of a friend's save cannot join that friend.
- **Link Play unlocked in the game.** It unlocks after Environment Level 2 in the Withered Wasteland.
- **The same gameplay options.** Everyone in the session needs the same setting of **Visitors can build everywhere** on the Play together page.

## Play on your home network

For players on the same Wi-Fi or home network. Nothing leaves your network.

1. Everyone opens **Play together** in the launcher and picks **Home network** (it is the default). On Android: **Settings**, **Link Play**, **Play
   together**.
2. Everyone presses **Play** and goes to the PC, **Link Play**, **Local connection** in the game.
3. The host picks **Invite Others to Visit**; the visitors pick **Visit a Friend** and choose the host.

There is nothing to type: PCs, handhelds and phones find each other.

Cafe, hotel and guest Wi-Fi often keeps devices apart, and then nobody can find anybody. Use **Internet** there. The same goes for a
tailnet: use **Internet** with the host's address.

**The host is not in the list?** The firewall of either device may be in the way. It must let TCP and UDP port 11452 in, and the game's own
UDP traffic.

## Play with consoles

Consoles on your home network that run PKP2NX with the `ldn_mitm` module are in the same list. This is experimental. It needs:

- **Home network**, as above. A console or a PKPal device can host.
- The same game version for everyone.
- A PKP2NX title that carries the game's own network number. A title built before PKP2NX had that does not show up; build it again.

On a console, **Visitors can build everywhere** is always on, except in PKP2NX's Vanilla Mode. PKPal cannot see that, so nobody is refused, but
each device follows its own setting: with yours off, you only look around in the story areas while the console's player can build there. Turn it
on in every PKPal for the same rules.

Mods and cheats do not have to match. Those that change the world pause while you play together: [Mods](mods.md#link-play-and-cloud-islands).

## Play over the internet

You need a **relay**: a small program that you or a friend runs, which every player connects out to. No relay is built in. Whoever runs it can
read the game's traffic that goes through it, so use one of someone you trust. The host can
run one from the launcher, or it can run on a server; the [full multiplayer page](multiplayer/README.md)
says how. Every room on the relay shows up in the game's own list.

1. Everyone opens the launcher, goes to **Play together**, picks **Internet** and types the relay's address (the player who runs it on
   their PC starts the relay there instead).
2. Everyone presses **Play**.
3. In the game, everyone goes to the PC in their first house, then **Link Play**, then **Local connection**.
4. The host picks **Invite Others to Visit**.
5. The visitors pick **Visit a Friend** and choose the host's room from the list.

That is all. Only whoever runs the relay forwards a port: every other player connects out to it, and the relay brings them together.

The list shows every open room on that relay of players on your release with the same shared options, so you can also join other players, and other
players can join you. If you only want your friends, make the room private.

## Make your room private

When you host, the game asks **"Would you like to set a Link Code?"**

- Say **yes**, pick a code and give it to your friends.
- Your room still shows up in the list, but only players who type the right Link Code get in.
- The game checks the code itself, the same way it does on a console.

Say **no** and anyone who sees the room can visit.

## Where it is in the game

| Step | Where |
|---|---|
| 1 | The PC in your first house |
| 2 | **Link Play** |
| 3 | **Local connection** |
| 4 | Host: **Invite Others to Visit**. Visitor: **Visit a Friend** |

**Online connection** in that menu is Nintendo's own service. It does not work here; always pick **Local connection**, also for play
over the internet.

## Options everyone must share

On the launcher's Play together page. On Android: **Settings**, **Link Play**:

| Option | What it does |
|---|---|
| **Visitors can build everywhere** | Visitors can use moves and items and build in the story areas too. |

It is experimental and off by default. Every PKPal player in the session needs the same setting, or the visit is refused. Consoles: see
[Play with consoles](#play-with-consoles).

PKPal does not support co-op saves made with other projects' co-op modes. To continue such a save, keep using the project it was made with. PKPal supports standard saves of the game, for example from Recompia or from a console.

Changes on the Play together page apply the next time the game starts.

## When it does not work

**The host's room is not in the list**

- Is everyone on the same release? The launcher and the phone app show their version in Settings.
- Did everyone pick the same choice at the top of the Play together page (**Internet** for all, or **Home network** for all)?
- Is **Visitors can build everywhere** the same for everyone?
- Did the host already pick **Invite Others to Visit**? There is no room to list before that.
- Did you change something on the Play together page while the game was running? Close the game and start it again.

**"Communication error" (9005) when visiting**

Two players have the same save. Each player needs a save of their own; a copied save needs a new game.

**Windows asks about `pkp.exe` the first time you host**

Allow it on **Private networks**. If you said no, allow `pkp.exe` in Windows Firewall, and check that your network is set to Private
(Windows Settings, Network & internet, your connection, Network profile type).

**The right Link Code is refused**

The host and the visitor must type exactly the same code. The host sets it when the game asks, right after **Invite Others to Visit**.

**Still stuck?**

[Open an issue](https://github.com/jerbanpls/pkpal/issues/new/choose) and attach `pkp.log` (in the game folder; on a phone, **Logs** in the app) from every player.
The [full multiplayer page](multiplayer/README.md) covers your own relay, port forwarding and the ports the game uses.
