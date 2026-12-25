<p><img src="docs/assets/pkpal-logo.svg" alt="PKPal" width="288"></p>

# PKPal: Pokopia on PC, Steam Deck, Android and Mac

[![Latest release](https://img.shields.io/badge/release-latest-2ea44f)](../../releases/latest)
[![Downloads](https://img.shields.io/badge/downloads-all%20releases-blue)](../../releases)
[![Star this project](https://img.shields.io/badge/%E2%98%86-star%20this%20project-gold)](../../stargazers)
[![Discord](https://img.shields.io/badge/Discord-join%20the%20server-5865F2?logo=discord&logoColor=white)](https://discord.pkp2nx.com)
[![Website](https://img.shields.io/badge/website-pkpal.recompia.com-informational)](https://pkpal.recompia.com)
[![License: GPL v3 or later](https://img.shields.io/badge/license-GPLv3%2B-blue)](LICENSE)

PKPal runs **Pokopia** natively on Windows, Linux, the Steam Deck, Android phones and Macs with Apple silicon. It is a native port, not an
emulator: your own device builds the game once from your own dump, game update **3.0.0**. PKPal adds Link Play on your home network,
Cloud Islands on your own server, save import, touch controls and optional extras. It is free and open source, with no account and no
telemetry. You must own the game and supply your own dump; no game data is included.

PKPal, by a co-creator of Recompia. An independent project, not the official Recompia.

**[Download the latest release](../../releases/latest)** ·
**Website: [pkpal.recompia.com](https://pkpal.recompia.com)** ·
**[Report a bug](../../issues)**

If PKPal works for you, please **star this project** (the ☆ Star button at the top right of this page). It is free, and it helps other
Pokopia players find PKPal.

## Website

| Page | What is on it |
|---|---|
| [Install](https://pkpal.recompia.com/install) | Step by step for every system, and the downloads |
| [Features](https://pkpal.recompia.com/features) | What PKPal adds, and what it does not do |
| [Play together](https://pkpal.recompia.com/play-together) | Link Play at home, with a Switch 1, and your own server |
| [Game guide](https://pkpal.recompia.com/guide) | A free player guide: skills, habitats, crafting, food, events |
| [Help and FAQ](https://pkpal.recompia.com/faq) | Answers to common questions and problems |
| [Privacy](https://pkpal.recompia.com/privacy) | What the app and the site send, and what they do not |

## Community

Join the Discord at [discord.pkp2nx.com](https://discord.pkp2nx.com). PKPal shares it with its sister project
[PKP2NX](https://pkp2nx.com) (the same game on a Switch 1) and has a section of its own there, with answers and a help forum. You need your own
legally obtained copy of the game. No game files, keys, dumps, or piracy requests are allowed there.

### Help PKPal grow

- **Join the Discord** for install help, release news and other players to visit.
- **Star this project** on GitHub (the ☆ Star button at the top right of this page).
- **Tell a friend** who plays Pokopia: send them [pkpal.recompia.com](https://pkpal.recompia.com).
- **Tell us how it runs** on your device, good or bad, in the Discord or as a [report](../../issues). Reports from Macs, handhelds and
  phones help most.

## Guides

| Guide | What it helps with |
|---|---|
| [PKPal guide](docs/guide.md) | Setup on every system, settings, controls, common problems, and where your files are |
| [Link Play guide](docs/link-play.md) | Visiting friends at home, with a Switch 1, or through your own relay |
| [Cloud Islands](docs/cloud-island/README.md) | Using Cloud Islands with a server you run yourself |
| [Save backups](docs/save-backups.md) | Automatic copies of your save, and putting one back |
| [Playing on more than one device](docs/syncing-saves.md) | Keeping one save in step between your devices |

## What's new in 1.0.0-pre3

- **Android:** PKPal asks you to close the game before you replace saves or update, so you do not lose progress. A save from another player
  on a PC now shows up in the game.
- **Windows:** no more freeze of a few seconds after **Play**, and no black window that flashes up.
- **Windows, Linux and Mac:** Set up leaves room for your other programs, and everything fits on small screens.
- **All systems:** PKPal tells you when the game stopped because of an error.

Full list: [CHANGELOG.md](CHANGELOG.md).

## What PKPal adds

- **The game as it is.** A new install plays the plain game. All you see added is a **Save** entry in the pause menu and a few extra tabs in
  the game's Settings.
- **Native.** No emulator, no Proton and no Wine.
- **Your saves come along.** Import a save from Eden, Ryujinx or a folder. Your old save is only read.
- **Extras are up to you.** Faster walking, faster text, sorting, storage tabs, crafting search, weather, cheats and offline achievements
  are all off, or at the game's own value, until you change them in the game's Settings.
- **Nothing goes online by itself.** No account, no telemetry, no public server. Even the check for updates is off until you switch it on.
  Every connection is listed in [PRIVACY.md](PRIVACY.md).

Everything in detail: [Features](https://pkpal.recompia.com/features).

## Getting started

### What you need

| | Linux | Android | Windows | macOS |
|---|---|---|---|---|
| System | 64-bit (x86_64), glibc 2.35 or later | Android 11 or later, arm64 | Windows 10 or later, 64-bit | macOS 13 or later, Apple silicon |
| Graphics | Vulkan 1.3 driver | Vulkan 1.3 | Vulkan 1.3 driver | included |
| Memory | | 12 GB recommended, 8 GB runs slowly | | |
| Free space | about 14 GB, besides your dump | about 12 GB, besides your dump | about 14 GB, besides your dump | about 14 GB, besides your dump |
| State | played by us | played by us | played by us on one laptop | built, not run by us yet |

Your dump is a folder with `base` and `updates`, or one `.nup` file. On a computer an `.nx` file works too.

Setup takes a while: the game is compiled and its shaders are translated on your device. You can pause it and carry on later.

### Quick start

1. Download the file for your system from the [latest release](../../releases/latest) or the [install page](https://pkpal.recompia.com/install):

   | System | File |
   |---|---|
   | Windows | `PKPal-<version>-windows-x64.zip` |
   | Linux, Steam Deck | `PKPal-<version>-linux-x86_64.tar.gz` |
   | Android | `PKPal-<version>-android-arm64.apk` |
   | macOS | `PKPal-<version>-macos-aarch64.zip` |

2. On a computer, extract it into a folder of its own and start **PKPal**. On Android, open the APK.
3. Choose your dump and let Set up finish. You can pause it and go on later.
4. Press **Play**.

Every release has a `SHA256SUMS.txt` to check your download. Every step in detail: [guide](docs/guide.md#quick-start).

<details>
<summary><strong>Windows notes</strong></summary>

1. Extract the zip into a plain folder such as `C:\PKPal`, not into a folder that OneDrive syncs.
2. Start `PKPal.exe`. PKPal is not signed: if SmartScreen warns, choose **More info**, then **Run anyway**.

</details>

<details>
<summary><strong>Linux and Steam Deck notes</strong></summary>

1. Start `PKPal` in its folder: double-click it, or run `./PKPal` in a terminal.
2. To start it from Steam, for example in Game Mode, use **Add to Steam** in the launcher's **Settings**.

On NixOS, see [docs/nixos.md](docs/nixos.md).

</details>

<details>
<summary><strong>Android notes</strong></summary>

1. Allow your browser or file manager to install apps if Android asks.
2. Copy your dump to the phone as folders: `base` and `updates`, or `exefs` and `romfs`.
3. On a phone with an Adreno GPU, press **Use the included Turnip driver** when Set up offers it.
4. Keep the phone plugged in and somewhere cool while it builds.

</details>

<details>
<summary><strong>macOS (Apple silicon) notes</strong></summary>

1. macOS stops PKPal the first time: open **System Settings**, **Privacy & Security**, and press **Open Anyway** next to PKPal.
2. If macOS offers to install its command line tools during Set up, accept: they hold the compiler.

We have not run the Mac version ourselves yet: reports are welcome.

</details>

## Play together

- **Link Play on your home network.** Phones and PCs with PKPal find each other by themselves: nothing to type, nothing leaves your network.
  Everyone plays their own save.
- **With a Switch 1.** PKPal and [PKP2NX](https://pkp2nx.com) players can visit each other over Link Play on the same home network, from
  PKPal 1.0.0-pre1 and PKP2NX 1.4-pre1 on.
- **Cloud Islands on a server you run yourself** (experimental). Type its address, or leave it empty and the feature stays off.
- **Over the internet:** only through a relay that you or a friend runs. PKPal has no relay of its own. Traffic through a relay is not
  encrypted, so use one run by someone you trust.

The [Link Play guide](docs/link-play.md) has the steps.

## Pokopia game guide

The website has a free player guide to Pokopia:

- [Overview](https://pkpal.recompia.com/guide): first steps and the story areas in order.
- [Skills](https://pkpal.recompia.com/guide-skills): the moves your Ditto can learn, and who teaches them.
- [Habitats and Mosslax](https://pkpal.recompia.com/guide-habitats): how habitats work, and the hard ones.
- [Crafting and power](https://pkpal.recompia.com/guide-crafting): materials, electricity and paint.
- [Food and farming](https://pkpal.recompia.com/guide-food): crops and cooking recipes.
- [Islands, events and DLC](https://pkpal.recompia.com/guide-islands): Dream and Cloud Islands, events and expansions.
- [Interactive tools](https://pkpal.recompia.com/guide-tools): look things up while you play.

## Known limits

- **Pokopia only**, with game update 3.0.0.
- **Movies:** on Linux, Mac and Android, the game's movies are not shown yet.
- **Memory on Android:** phones with 8 GB run the game slowly, most of all in busy towns.
- **Touch screens:** **Hold to Sort** in the bag does not react.
- **Cloud Islands** works only with your own server. There is no connection to official servers.
- **You build the game yourself:** releases contain the tools, never the game. The first Set up takes a while.

All known issues are in the [changelog](CHANGELOG.md).

## FAQ

**Is PKPal an emulator?**
No. PKPal translates the game's code into a program for your device, once, and then runs it directly.

**Does it run on the Steam Deck?**
The Linux version supports it, and you can start PKPal from Game Mode. We tested Linux on a desktop PC, not on a Steam Deck yet.

**How long does Set up take?**
About 20 minutes on a fast desktop PC, about an hour and a half on a laptop with a small processor, and 2 to 3 hours on a phone. Finished
work is kept if you pause.

**Can I bring my save?**
Yes, from Eden, Ryujinx or a folder, on the launcher's **Saves** page. PKPal also supports standard saves from PKP2NX. Back up your save first.

**Can I play with someone on a Switch 1?**
Yes, with [PKP2NX](https://pkp2nx.com) on the Switch 1. See [Play together](#play-together).

**Where can I get the game or a dump?**
Not here. Use only a dump of a game you own. Requests for game files, keys or dumps are closed.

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

PKPal is not affiliated with, endorsed by or sponsored by Nintendo, Creatures Inc., GAME FREAK inc., The Pokémon Company or Koei Tecmo.
Pokémon and Pokémon Pokopia are trademarks of their owners.

## Credits and licence

PKPal is based on Recompia, which grew from [drako's Pokopia Recomp](https://github.com/drakolordx7/switch2-recomp). Thank you to everyone who built
them, and to the projects in [CREDITS.md](CREDITS.md).

PKPal is free software under the [GNU GPL, version 3 or later](LICENSE). Parts from other projects keep their own licences.
[Contributing](CONTRIBUTING.md) · [Security](SECURITY.md) · [Legal](LEGAL.md) · [Privacy](PRIVACY.md)
