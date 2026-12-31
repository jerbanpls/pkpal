<p align="center"><img src="docs/assets/pkpal-logo.png" alt="PKPal" width="480"></p>

# PKPal: Pokopia on PC, Steam Deck, Android, and Mac

[![Latest release](https://img.shields.io/badge/release-latest-2ea44f)](../../releases/latest)
[![Downloads](https://img.shields.io/badge/downloads-all%20releases-blue)](../../releases)
[![Star this project](https://img.shields.io/badge/%E2%98%86-star%20this%20project-gold)](../../stargazers)
[![Discord](https://img.shields.io/badge/Discord-join%20the%20server-5865F2?logo=discord&logoColor=white)](https://discord.pkp2nx.com)
[![Website](https://img.shields.io/badge/website-pkpal.recompia.com-informational)](https://pkpal.recompia.com)
[![License: GPL v3 or later](https://img.shields.io/badge/license-GPLv3%2B-blue)](LICENSE)

PKPal runs **Pokopia** natively on Windows, Linux, the Steam Deck, Android phones, and Macs with Apple silicon. It is a native port, not an
emulator: your own device builds the game once from your own dump, game update **3.0.0**. PKPal adds Link Play on your home network,
Cloud Islands on your own server, save import, touch controls, and optional extras. It is free and open source, with no account and no
telemetry. You must own the game and supply your own dump; no game data is included.

> [!NOTE]
> **You Do Not Need Game Update 3.0.1.** The three game bugs it fixes are already fixed in PKPal, from 1.0.0-pre6 on. Stay on **3.0.0**:
> PKPal does not accept a 3.0.1 dump. [See the three fixes](#whats-new-in-100-pre6).

PKPal, by a co-creator of Recompia. An independent project, not the official Recompia.

**[Download the Latest Release](../../releases/latest)** ·
**Website: [pkpal.recompia.com](https://pkpal.recompia.com)** ·
**[Report a Bug](../../issues)**

If PKPal works for you, please **star this project** (the ☆ Star button at the top right of this page). It is free, and it helps other
Pokopia players find PKPal.

## Website

| Page | What Is on It |
|---|---|
| [Install](https://pkpal.recompia.com/install) | Step by step for every system, and the downloads |
| [Features](https://pkpal.recompia.com/features) | What PKPal adds, and what it does not do |
| [Play Together](https://pkpal.recompia.com/play-together) | Link Play at home, with a Switch 1, and your own server |
| [Game Guide](https://pkpal.recompia.com/guide) | A free player guide: skills, habitats, crafting, food, and events |
| [Help and FAQ](https://pkpal.recompia.com/faq) | Answers to common questions and problems |
| [Privacy](https://pkpal.recompia.com/privacy) | What the app and the site send, and what they do not |

## Community

Join the Discord at [discord.pkp2nx.com](https://discord.pkp2nx.com). PKPal shares it with its sister project
[PKP2NX](https://pkp2nx.com) (the same game on a Switch 1) and has a section of its own there, with answers and a help forum. You need your own
legally obtained copy of the game. No game files, keys, dumps, or piracy requests are allowed there.

### Help PKPal Grow

- **Join the Discord** for install help, release news, and other players to visit.
- **Star This Project** on GitHub (the ☆ Star button at the top right of this page).
- **Tell a Friend** who plays Pokopia: send them [pkpal.recompia.com](https://pkpal.recompia.com).
- **Tell Us How It Runs** on your device, good or bad, in the Discord or as a [report](../../issues). Reports from Macs, handhelds, and
  phones help most.

## Guides

| Guide | What It Helps With |
|---|---|
| [PKPal Guide](docs/guide.md) | Setup on every system, settings, controls, common problems, and where your files are |
| [Link Play Guide](docs/link-play.md) | Visiting friends at home, with a Switch 1, or through your own relay |
| [Cloud Islands](docs/cloud-island/README.md) | Using Cloud Islands with a server you run yourself |
| [Save Backups](docs/save-backups.md) | Automatic copies of your save, and putting one back |
| [Playing on More Than One Device](docs/syncing-saves.md) | Keeping one save in step between your devices |

## What's New in 1.0.0-pre6

- **The Three Bugs Fixed by Game Update 3.0.1:** PKPal fixes them on 3.0.0 with its own repairs, which are always on. You do not need 3.0.1.
  - **Snowflake Party Cooking Pot:** You can cook at it before you finish the request for the ordinary party cooking pot.
  - **Professor Tangrowth's Accessory:** You can always take it off again.
  - **100,000-Point Photo Challenge:** The English text now shows 100,000 points instead of 10,000.
- **Faster Setup:** Setup takes less time, especially on small PCs. On Windows, Mac, and Linux, you can play before all shaders are ready.
- **Safer Save Backups:** PKPal never removes the backups you make yourself to make room for automatic ones.

Full list: [CHANGELOG.md](CHANGELOG.md).

## What PKPal Adds

- **The Game as It Is:** A new install plays the plain game. All you see added is a **Save** entry in the pause menu and a few extra tabs in
  the game's Settings.
- **Native:** PKPal uses no emulator, no Proton, and no Wine.
- **Your Saves Come Along:** Import a save from Eden, Ryujinx, or a folder. Your old save is only read.
- **Mods Are Up to You:** Auto-Run, a minimap, more storage, undo, free crafting, offline achievements, and more. They are all off, or at the game's
  own value, until you change them. [The full list](docs/mods.md).
- **Vanilla Mode:** One switch plays the game without any of them.
- **Nothing Goes Online by Itself:** There is no account, no telemetry, and no public server. Even the check for updates is off until you switch it on.
  Every connection is listed in [PRIVACY.md](PRIVACY.md).

Everything in detail: [Features](https://pkpal.recompia.com/features).

## Getting Started

### What You Need

| | Linux | Android | Windows | macOS |
|---|---|---|---|---|
| System | 64-bit (x86_64), glibc 2.35 or later | Android 11 or later, arm64 | Windows 10 or later, 64-bit | macOS 13 or later, Apple silicon |
| Graphics | Vulkan 1.3 driver | Vulkan 1.3 | Vulkan 1.3 driver | Included |
| Memory | | 12 GB recommended, 8 GB runs slowly | | |
| Free Space | About 14 GB, besides your dump | About 12 GB, besides your dump | About 14 GB, besides your dump | About 14 GB, besides your dump |
| State | Played by us | Played by us | Played by us on one laptop | Built, not run by us yet |

Your dump is a folder with `base` and `updates`, or one `.nup` file. On a computer an `.nx` file works too.

Setup takes a while: the game is compiled and its shaders are translated on your device. You can pause it and carry on later.

### Quick Start

1. Download the file for your system from the [latest release](../../releases/latest) or the [install page](https://pkpal.recompia.com/install):

   | System | File |
   |---|---|
   | Windows | `PKPal-<version>-windows-x64.zip` |
   | Linux, Steam Deck | `PKPal-<version>-linux-x86_64.tar.gz` |
   | Android | `PKPal-<version>-android-arm64.apk` |
   | macOS | `PKPal-<version>-macos-aarch64.zip` |

2. On a computer, extract it into a folder of its own and start **PKPal**. On Android, open the APK.
3. Choose your dump and let setup finish. You can pause it and continue later.
4. Press **Play**.

Every release has a `SHA256SUMS.txt` to check your download. Every step in detail: [guide](docs/guide.md#quick-start).

<details>
<summary><strong>Windows Notes</strong></summary>

1. Extract the zip into a plain folder such as `C:\PKPal`, not into a folder that OneDrive syncs.
2. Start `PKPal.exe`. PKPal is not signed: if SmartScreen warns, choose **More info**, then **Run anyway**.

</details>

<details>
<summary><strong>Linux and Steam Deck Notes</strong></summary>

1. Start `PKPal` in its folder: double-click it, or run `./PKPal` in a terminal.
2. To start it from Steam, for example in Game Mode, use **Add to Steam** in the launcher's **Settings**.

On NixOS, see [docs/nixos.md](docs/nixos.md).

</details>

<details>
<summary><strong>Android Notes</strong></summary>

1. Allow your browser or file manager to install apps if Android asks.
2. Copy your dump to the phone as folders: `base` and `updates`, or `exefs` and `romfs`.
3. On a phone with an Adreno GPU, press **Use the included Turnip driver** when setup offers it.
4. Keep the phone plugged in and somewhere cool while it builds.

</details>

<details>
<summary><strong>macOS (Apple Silicon) Notes</strong></summary>

1. macOS stops PKPal the first time: open **System Settings**, **Privacy & Security**, and press **Open Anyway** next to PKPal.
2. If macOS offers to install its command line tools during setup, accept: they hold the compiler.

We have not run the Mac version ourselves yet: reports are welcome.

</details>

## Play Together

- **Link Play on Your Home Network:** Phones and PCs with PKPal find each other by themselves: nothing to type, nothing leaves your network.
  Everyone plays their own save.
- **With a Switch 1:** PKPal and [PKP2NX](https://pkp2nx.com) players can visit each other over Link Play on the same home network, from
  PKPal 1.0.0-pre1 and PKP2NX 1.4-pre1 on.
- **Cloud Islands on a Server You Run Yourself (Experimental):** Type its address, or leave it empty and the feature stays off.
- **Over the Internet:** This works only through a relay that you or a friend runs. PKPal has no relay of its own. Traffic through a relay is not
  encrypted, so use one run by someone you trust.

The [Link Play Guide](docs/link-play.md) has the steps.

## Pokopia Game Guide

The website has a free player guide to Pokopia:

- [Overview](https://pkpal.recompia.com/guide): first steps and the story areas in order.
- [Skills](https://pkpal.recompia.com/guide-skills): the moves your Ditto can learn, and who teaches them.
- [Habitats and Mosslax](https://pkpal.recompia.com/guide-habitats): how habitats work, and the hard ones.
- [Crafting and Power](https://pkpal.recompia.com/guide-crafting): materials, electricity, and paint.
- [Food and Farming](https://pkpal.recompia.com/guide-food): crops and cooking recipes.
- [Islands, Events, and DLC](https://pkpal.recompia.com/guide-islands): Dream and Cloud Islands, events, and expansions.
- [Interactive Tools](https://pkpal.recompia.com/guide-tools): look things up while you play.

## Known Limits

- **Game Version:** PKPal runs only Pokopia with game update 3.0.0. Update 3.0.1 is not supported, and you do not need it: PKPal already fixes
  the same three bugs.
- **Memory on Android:** Phones with 8 GB run the game slowly, especially in busy towns.
- **Cloud Islands:** This feature works only with your own server. There is no connection to official servers.
- **You Build the Game Yourself:** Releases contain the tools, never the game. The first setup takes a while.

All known issues are in the [changelog](CHANGELOG.md).

## FAQ

**Is PKPal an Emulator?**
No. PKPal translates the game's code into a program for your device, once, and then runs it directly.

**Do I Need Game Update 3.0.1?**
No. Stay on 3.0.0. PKPal 1.0.0-pre6 and later already fix the same three game bugs, and PKPal does not accept a 3.0.1 dump.

**Does It Run on the Steam Deck?**
The Linux version supports it, and you can start PKPal from Game Mode. We tested Linux on a desktop PC, not on a Steam Deck yet.

**How Long Does Setup Take?**
About 20 minutes on a fast desktop PC, about an hour and a half on a laptop with a small processor, and 2 to 3 hours on a phone. Finished
work is kept if you pause.

**Can I Bring My Save?**
Yes, from Eden, Ryujinx, or a folder, on the launcher's **Saves** page. PKPal also supports standard saves from PKP2NX. Back up your save first.

**Can I Play with Someone on a Switch 1?**
Yes, with [PKP2NX](https://pkp2nx.com) on the Switch 1. See [Play Together](#play-together).

**Where Can I Get the Game or a Dump?**
Not here. Use only a dump of a game you own. Requests for game files, keys, or dumps are closed.

More answers: [Help and FAQ on the website](https://pkpal.recompia.com/faq).

## Documentation

- [docs/guide.md](docs/guide.md): everything about using PKPal
- [docs/link-play.md](docs/link-play.md): Link Play, step by step
- [docs/cloud-island/README.md](docs/cloud-island/README.md): Cloud Islands on your own server
- [docs/command-line.md](docs/command-line.md): the launcher's command line
- [docs/linux-port.md](docs/linux-port.md): building and porting notes for Linux
- [CONTRIBUTING.md](CONTRIBUTING.md): sending a fix, and [building from source](CONTRIBUTING.md#building-from-source)
- [PRIVACY.md](PRIVACY.md): every connection PKPal can make
- [SECURITY.md](SECURITY.md): reporting a security problem

## Legal

> [!IMPORTANT]
> **You must own the game and supply your own dump of it**, with game update **3.0.0**. PKPal contains no game files and no keys, and
> it does not help you get them. See [LEGAL.md](LEGAL.md).

What you build from your dump contains game data, so don't share it.

PKPal is not affiliated with, endorsed by, or sponsored by Nintendo, Creatures Inc., GAME FREAK inc., The Pokémon Company, or Koei Tecmo.
Pokémon and Pokémon Pokopia are trademarks of their owners.

## Credits and License

PKPal is based on Recompia, which grew from [drako's Pokopia Recomp](https://github.com/drakolordx7/switch2-recomp). Thank you to everyone who built
them, and to the projects in [CREDITS.md](CREDITS.md).

PKPal is free software under the [GNU GPL, version 3 or later](LICENSE). Parts from other projects keep their own licenses.
[Contributing](CONTRIBUTING.md) · [Security](SECURITY.md) · [Legal](LEGAL.md) · [Privacy](PRIVACY.md)
