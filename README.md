<p><img src="docs/assets/pkpal-logo.svg" alt="PKPal" width="288"></p>

**Pokémon Pokopia, running natively on Linux, Android, Windows and macOS, built on your own device from your own copy of the game.**

PKPal, by a co-creator of Recompia. An independent project, not the official Recompia.

**[Download](https://github.com/jerbanpls/pkpal/releases)** ·
[Guide](docs/guide.md) ·
[Website](https://pkpal.recompia.com) ·
[Changelog](CHANGELOG.md) ·
[Report a problem](https://github.com/jerbanpls/pkpal/issues) ·
[Discord](https://discord.pkp2nx.com)

> [!IMPORTANT]
> **You must own the game and supply your own dump of it**, with game update **3.0.0**. PKPal contains no game files and no keys, and
> it does not help you get them. See [LEGAL.md](LEGAL.md).

## Play together, at home first

- **Link Play on your home network.** Phones and PCs with PKPal find each other by themselves: nothing to type, nothing leaves your network.
  Everyone plays their own save.
- **Cloud Islands on a server you run yourself** (experimental). Type its address, or leave it empty and the feature stays off.
- **Over the internet:** only through a relay that you or a friend runs. PKPal has no relay of its own. Traffic through a relay is not
  encrypted, so use one run by someone you trust.

The [Link Play guide](docs/link-play.md) has the steps.

## What it is

- **The game as it is.** A new install plays the plain game. All you see added is a **Save** entry in the pause menu and a few extra tabs in
  the game's Settings.
- **Native.** No emulator, no Proton and no Wine. Your device builds the game from your dump, once.
- **Extras are up to you.** Faster walking, faster text, sorting, storage tabs, crafting search, weather, cheats and offline achievements
  are all off, or at the game's own value, until you change them in the game's Settings.
- **Nothing goes online by itself.** No account, no telemetry, no public server. Even the check for updates is off until you switch it on.
  Every connection is listed in [PRIVACY.md](PRIVACY.md).

## What you need

| | Linux | Android | Windows | macOS |
|---|---|---|---|---|
| System | 64-bit (x86_64), glibc 2.35 or later | Android 11 or later, arm64 | Windows 10 or later, 64-bit | macOS 13 or later, Apple silicon |
| Graphics | Vulkan 1.3 driver | Vulkan 1.3 | Vulkan 1.3 driver | included |
| Memory | | 12 GB recommended | | |
| Free space | about 14 GB, besides your dump | about 12 GB, besides your dump | about 14 GB, besides your dump | about 14 GB, besides your dump |
| State | played by us | played by us | built, not tested by us | built, not tested by us |

Your dump is a folder with `base` and `updates`, or one `.nup` file. On a computer an `.nx` file works too.

Setup takes a while: the game is compiled and its shaders are translated on your device. You can pause it and carry on later.

## Install

1. Download the file for your system from the [releases page](https://github.com/jerbanpls/pkpal/releases):

   | System | File |
   |---|---|
   | Linux | `PKPal-<version>-linux-x86_64.tar.gz` |
   | Android | `PKPal-<version>-android-arm64.apk` |
   | Windows | `PKPal-<version>-windows-x64.zip` |
   | macOS | `PKPal-<version>-macos-aarch64.zip` |

2. On a computer, extract it into a folder of its own and start **PKPal**. On Android, open the APK.
3. Choose your dump, let the setup finish, and press **Play**.

Every release has a `SHA256SUMS.txt` to check your download. Every step in detail: [guide](docs/guide.md).

## Credits and licence

PKPal is based on Recompia, which grew from [drako's Pokopia Recomp](https://github.com/drakolordx7/switch2-recomp). Thank you to everyone who built
them, and to the projects in [CREDITS.md](CREDITS.md).

PKPal is free software under the [GNU GPL, version 3 or later](LICENSE). Parts from other projects keep their own licences.
[Contributing](CONTRIBUTING.md) · [Security](SECURITY.md) · [Legal](LEGAL.md) · [Privacy](PRIVACY.md)

PKPal is not affiliated with, endorsed by or sponsored by Nintendo, Creatures Inc., GAME FREAK inc., The Pokémon Company or Koei Tecmo.
Pokémon and Pokémon Pokopia are trademarks of their owners.
