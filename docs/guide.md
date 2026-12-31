# PKPal guide

Everything about PKPal that is not on the [front page](../README.md): what it does, how to set it up on each platform, Link Play,
common problems and where your files are.

You need your own copy of the game and your own dump of it, with game update **3.0.0**: no game files are included. PKPal is made for Linux,
Android, Windows and macOS. We tried the Windows version on one laptop and have not run the macOS version yet; reports are welcome.

## Features

### Play together (Link Play)
- **Visit a friend's island, or invite them to yours**, on the same Wi-Fi: phones and PCs find each other by themselves.
- **Over the internet** through a relay that you or a friend runs.
- **Cloud Islands** (experimental) on a server you run yourself.
- Set it up in the launcher's **Play together** page. No files to edit.
- Step-by-step guide: [Playing together](#playing-together).

### Import your saves
- **Already playing on Eden or Ryujinx?** One button on the **Saves** page finds your save and brings it over. Your emulator's copy isn't touched.
- **Got a save somewhere else?** Pick its folder (the one with `B00`, `G00` and `S00` inside).
- **Your current save is never deleted.** It's kept as a backup folder first.
- **Co-op saves are not supported.** PKPal does not support co-op saves made with other projects' co-op modes. To continue such a save, keep using the project it was made with. PKPal supports standard saves of the game, for example from Recompia or from a console.
- If a save can't be written (a full disk, OneDrive or antivirus holding the file), your last good save is kept and the game tells you.

### Easy setup
- **Use your dump as it comes:** a folder (with `base` and `updates`) or a single `.nup` or `.nx` file.
- **Clear messages if something is wrong with your dump:** the wrong game version, a missing update, or files damaged while copying. The launcher tells you what to do.
- **Checks before it starts:** enough disk space, a working graphics driver, enough memory.
- **Use fewer cores** keeps your PC usable while it builds. You can pause and carry on later.
- **Updates are quick:** only the parts that changed are rebuilt.
- **Look for a new version now** in **Settings**, under **New versions**, looks for a new version. The launcher also looks at each start if you switch that on there (off by default).

### Controls
- **Any controller:** Xbox, PlayStation, Switch Pro and more, with rumble and motion. Buttons follow the Switch layout by default.
- **Keyboard and mouse.** The mouse also works in menus: click to confirm the highlighted item; scroll or use the arrow keys to move the highlight.
- **Change any button** on the F1 **Controls** page.
- **On-screen button icons match what you're holding:** keyboard, Xbox, PlayStation, Steam Controller or Switch.
- **Typing your name** works with a controller, mouse or keyboard.
- **Quit without Alt+F4:** hold Select and Start (View and Menu on an Xbox pad), or use **Quit game** in F1.
- **Open the F1 menu from a controller:** click both sticks (L3 + R3); change or turn it off with `[overlay] pad` in `controls.ini` (`none` = off). It cannot be the quit combination.

### Steam Deck and handhelds
- Steam Deck, Legion Go S and other handhelds are recognised: controller icons stay on screen and the picture size suits the screen.
- 16:10 screens are filled edge to edge, with no black bars.
- Runs natively on SteamOS, with handheld speed-ups.
- The launcher runs natively there too: see [Linux, SteamOS and the Steam Deck](#linux-steamos-and-the-steam-deck).

### Android phones and tablets
- **One APK for arm64 phones and tablets** (Android 11 or later, Vulkan 1.3). It holds no game files: the game is built on the phone from your own dump, with no PC needed.
- **Touch controls or a controller.** The touch controls hide by themselves when a USB or Bluetooth controller is connected. Drag on an empty part of the screen to turn the camera.
- **Phone defaults chosen for you:** the resolution, frame rate limit and memory settings fit the phone's GPU and memory on the first start. You can change them in the app's **Settings**.
- **Link Play** works on the phone too: see [Playing together](#playing-together).
- Set up and play: see [Android](#android).

### Graphics
- **Play at any resolution**, 4K and above. Lower **Render scale** if it runs slowly.
- **Quality presets** (Switch 2, High, Ultra) set how far you can see and how sharp textures are.
- **HDR** on HDR screens.
- **Window, borderless or full screen.** Choose the monitor, cap the frame rate, show an FPS counter. Its **Counter Detail** **Full** also shows the input lag: the time from reading your input to seeing it on the screen, where the graphics driver can tell. The **Preparing shaders** message can be hidden: **Shader Message** in the game's **Settings**, **Graphics**, or in the launcher's **Settings**. Alt+Enter switches modes while playing.
- **Upscalers:** FSR 1 and NVIDIA Image Scaling work.
- **FSR 3 and DLSS / DLAA are there but don't look good yet** and need rework. Leave them off for now.

### Mods, cheats, and Vanilla Mode
All of them are off until you switch them on, and **Vanilla Mode** plays the game without any. [The list and how to use them](mods.md).

### In-game settings
Press **F1** in the game to change graphics, controls and sound (volume, output device, mute when the window is in the background). Most changes apply straight away.

On Android, open the game's pause menu, then **Settings**: the phone's display rows are on the **Display** and **Performance** tabs (see [Android settings](#android-settings)).

## Quick start

Pick your system: [Linux, SteamOS and the Steam Deck](#linux-steamos-and-the-steam-deck), [Android](#android), [Windows](#windows) or
[macOS](#macos). On a computer, F1 opens the settings in game, and middle mouse toggles Joy-Con 2 mouse mode (point and click to place and
break blocks).

### Linux, SteamOS and the Steam Deck

1. Download `PKPal-<version>-linux-x86_64.tar.gz` from the [releases page](https://github.com/jerbanpls/pkpal/releases) and extract it into a folder of its own (for example in your home folder). It needs a 64-bit PC with glibc 2.35 or later and a Vulkan 1.3 driver.
2. Start `PKPal` in that folder (double-click it, or `./PKPal` in a terminal). Choose your dump and press **Set up**: it compiles the game, then builds the shader cache. You can pause and continue later.
3. Press **Play**.

Nothing runs through Proton or Wine: the launcher, the game, the shader translator and the build tools are all native Linux programs.

To start from Steam (Game Mode on the Deck): use **Add to Steam** in the launcher's Settings, or in Desktop Mode **Add a Non-Steam Game**, picking `PKPal` and leaving the launch options empty. The shortcut opens the launcher; then press Play.

### Android

**What you need:**
- An arm64 phone or tablet with Android 11 or later and Vulkan 1.3. The included Mesa Turnip driver lists Adreno 6xx, 7xx and 8xx GPUs (Snapdragon 8 Gen 1 to 8 Gen 3 and 8 Elite). 12 GB of RAM is recommended; phones with less get a [low memory profile](#common-problems). Phones with other GPUs (Exynos, Mali and others) use the phone's own driver and cautious defaults, and are far less tested. On them, **Settings**, **GPU driver** can install a driver zip built for that GPU (such as Mesa PanVK for Mali); this is Experimental, and **Use the system driver** there undoes it.
- Your own decrypted dump of the game: the same folder the PC launcher takes (`base` and `updates`, or `exefs` and `romfs`), or a single `.nup` file. About 8.25 GB. The app never downloads game data and includes no game files.
- Free space: about 8.25 GB for the game files, 2.6 GB while the game is built (0.6 GB stay) and 6.6 GB for the shaders. Translating the shaders on the phone needs 12 GB free when it starts.

**Set up:**
1. Download `PKPal-<version>-android-arm64.apk` from the [releases page](https://github.com/jerbanpls/pkpal/releases) and open it on the phone. Allow your browser or file manager to install apps if Android asks. If Google Play Protect asks to send the app for a security check, you can press **Don't send**: PKPal is installed all the same.
2. Copy your dump to the phone: connect it to the PC with a USB cable, choose **File transfer** on the phone, and copy the whole folder, or the `.nup` file, into the phone's `Download` folder. A microSD card or a USB drive works too. Copy in binary mode: a text-mode FTP copy damages the files.
3. Open PKPal and press **Get started**. On **Storage access**, press **Allow storage access** and allow access to all files: the app reads your dump where it is and keeps its own data in `/sdcard/PKPal`. If a Recompia folder is on the phone, the app asks what to do with it: see [Coming from Recompia](#coming-from-recompia).
4. On **Game files**, a dump in `Download` or at the top of the phone's storage is listed under **Found on this phone**. Otherwise press **Choose a folder**, or **Choose a .nup file**, and pick it. A folder is checked and read where it is, nothing is copied. A `.nup` file on the phone's own storage is mostly read where it is too: only its compressed part is unpacked into `/sdcard/PKPal/dump`, so leave the file in its place. (A folder the app cannot read in place is offered as a copy into `/sdcard/PKPal/dump` instead.)
5. On **Build**, press **Start building**. The game is built on the phone from your files: about 45 minutes on a Snapdragon 8 Gen 3 phone on a charger, longer on slower or hot phones. Keep the phone plugged in and somewhere cool. The build goes on with the app closed, and **Pause** keeps finished work.
6. On phones with an Adreno GPU, the **Graphics driver** step comes next: press **Use the included Turnip driver**. The phone's own driver shows a black picture in this game.
7. On **Shaders**, press **Translate on this phone** (about 1.5 to 2 hours on the same phone; it can be paused). Or, if you have PKPal or Recompia on a PC, copy its `shader_cache` folder (without its `corpus` folder) to `/sdcard/PKPal/shader_cache` and press **Import a shader cache from a PC install**: that skips the long translation.
8. Press **Play**.

**How to get your game files onto the phone** on the app's Home has the same steps.

#### Touch controls and controllers

- **Touch controls** show when no controller is connected. The menu button on screen opens the touch menu: **Hide touch controls**, **Edit layout** (drag a control to move it; tap one, then **Smaller** or **Bigger**), **Exit to PKPal** and **Back to the game**.
- Drag on an empty part of the screen to turn the camera; a short tap there goes to the game. Sensitivity and inverted axes are in the app's **Settings**, **Touch camera**.
- **Controllers** over USB or Bluetooth work. The touch controls hide while one is connected (**Hide when a controller is connected** in **Settings**).
- Opacity, size, vibration and **Reset touch layout** are in the app's **Settings**, **Touch controls**.
- **Touch screen: Full (Experimental)** in the touch menu plays with your fingers alone. The game draws its own round buttons on the right. Put your left thumb down in the bottom left corner for the walking stick: a leaf shows the way you push, and it turns purple when you run. Tap **Run** to walk instead. Drag anywhere else to look around, pinch to change the camera's distance, and swipe on the move wheel to change moves.
- **Edit layout** works there too: drag a round button, or tap one and press **Smaller** or **Bigger**. A wide, a normal and an upright or folded-out screen each keep their own layout. The names under the buttons can be turned off with **Button names in full touch**.

#### Android settings

The app's **Settings** has the display, touch controls, gameplay, Link Play, Cloud Islands server, GPU driver and update settings; most apply the next time the game starts. In the game, the pause menu's **Settings** has these on the **Display** tab:

| Setting | What it does |
|---|---|
| **Frame Rate Limit** | Each choice is a whole number of the screen's refreshes. 30 by default; lower runs cooler and steadier. |
| **Resolution** | The 3D picture's resolution, from 15% to 100% of the screen per side. Menus and text stay sharp. Changes at once: lower it if the phone gets hot or slow. The first start picks a share of the screen that suits the phone's GPU. |
| **Dynamic Resolution** | Off by default. Lowers the resolution below the one above while the GPU falls behind, and raises it back up to it. **Dynamic Resolution Mode** picks **GPU Time** or **Heat** (also holds it below what keeps the phone from throttling). |

And on the **Performance** tab:

| Setting | What it does |
|---|---|
| **Upscaler** | **SGSR** (Snapdragon Game Super Resolution, the default and the recommended choice: cheaper and steadier) sharpens the enlarged 3D picture. **SGSR 2** builds more detail over several frames, but costs more and can shimmer slightly while moving; it is not offered on phones with the low memory profile. **Off** stretches the picture. Menus stay sharp either way. Applies when the settings are saved. |
| **Sharpness** | How much SGSR 2 sharpens its picture (SGSR does not use it). Changes at once. |

### Windows

1. Download `PKPal-<version>-windows-x64.zip` from the [releases page](https://github.com/jerbanpls/pkpal/releases) and extract it into a folder of its own.
2. Start `PKPal.exe`. PKPal is not signed: if SmartScreen warns, choose **More info**, then **Run anyway**. Choose your dump and press **Set up**. You can pause and continue later.
3. Press **Play**.

### macOS

Built, but not tested by us yet. It needs a Mac with Apple silicon and macOS 13 or later.

1. Download `PKPal-<version>-macos-aarch64.zip` from the [releases page](https://github.com/jerbanpls/pkpal/releases) and unpack it.
2. Open **PKPal**. It is not notarized by Apple, so macOS stops it the first time: open **System Settings**, **Privacy & Security**, and press **Open Anyway** next to PKPal.
3. Choose your dump and press **Set up**. If macOS offers to install its command line tools, accept: they hold the compiler.
4. Press **Play**.

## Coming from Recompia

PKPal is a program of its own. It lives next to Recompia and never changes a Recompia install without asking.

- **On a computer:** extract PKPal into its own folder, not over Recompia. Bring your save over with the import on the **Saves** page: the source is only read.
- **On Android:** on the first start the app asks once what happens with `/sdcard/Recompia`:
  - **Copy my save** copies the save and the players. Your old folder stays whole and Recompia keeps working. This is the normal choice.
  - **Move everything** renames the folder, so game files, shaders and settings come along at once. Recompia then starts empty.
  - **Start fresh** leaves the old folder alone.
  The game is built again in each case, because the new app has its own.
- **Two devices with copies of the same save cannot visit each other** in Link Play. Each player needs a save of their own.
- PKPal's Link Play does not meet players of Recompia.

## Replacement game files and translations

You can layer a folder of replacement files (a text or texture mod, a translation) over the game without touching the game dump: write its path as `romfs_mod` under `[fs]` in `pkp.ini`. Nothing is bundled with this project; get a mod from its author.

The folder you choose must look like the game's own `romfs`: the same files and folders, starting at the top level. Its files replace the game's files with the same path, folders are merged, and files that only the mod has are served as well.

```text
MyMod/                       <- the path for romfs_mod
├── LD_C0_R.BIN              <- same path as in the game's romfs
├── LI_C0_R.IDX
└── motor_asset_re/
    └── ...
```

If a download has an outer folder (for example `3.0.0/romfs/...`), choose the inner `romfs` folder, the one that contains `LD_C0_R.BIN`, not the outer one. If the folder level is wrong, `pkp.log` says that none of the mod's files replaces a game file. Mods that replace files containing shaders are not supported.

### Mods e traduções (Português do Brasil)

Você pode colocar uma pasta de arquivos de substituição (um mod de texto ou de texturas, uma tradução) por cima do jogo sem mexer no dump: escreva o caminho dela em `romfs_mod`, em `[fs]` no `pkp.ini`. Este projeto não inclui nenhum mod; peça ao autor do mod.

A pasta escolhida precisa ter a mesma estrutura da pasta `romfs` do jogo: os mesmos arquivos e pastas, a partir do nível mais alto. Os arquivos dela substituem os arquivos do jogo com o mesmo caminho, as pastas são mescladas, e arquivos que só existem no mod também são usados.

Se o download tiver uma pasta externa (por exemplo `3.0.0/romfs/...`), escolha a pasta `romfs` de dentro, a que contém `LD_C0_R.BIN`, e não a pasta externa. Se o nível da pasta estiver errado, o `pkp.log` avisa que nenhum arquivo do mod substitui um arquivo do jogo. Mods que substituem arquivos com shaders não são suportados.

## Updating from an older version

Your saves, settings and shaders stay.

**On a computer:** open **Settings** in PKPal. Under **New versions**, press **Look for a new version now**, then **Download and install**. PKPal downloads the new release, checks it, and swaps its own files. Close PKPal and open it again. If the release changes the game code, press **Finish update**: it builds the game program again from your game files. Shaders and saves are kept.

**By hand on a computer:** download the new package from the [releases page](https://github.com/jerbanpls/pkpal/releases), close the game and the launcher, and extract it over your install, into the same folder. It holds no saves, settings, shader cache or game files, so nothing of yours is replaced.

Copy the `save` folder somewhere first if you want a backup. A save that a newer version wrote may not load in an older one.

**Android:** press **Check now** in the app's **Settings**, **Updates**, then **Update to** the new version. Or download the new `PKPal-<version>-android-arm64.apk` from the [releases page](https://github.com/jerbanpls/pkpal/releases) and install it over the app you have. Your saves, settings, shader cache and game files in `/sdcard/PKPal` stay. If Home then shows **Set up again**, press it: the new version brings new build tools or a new game interface, so the game is built again on the phone. Saves and shaders are kept.

## Playing together

Link Play puts several players on one island. Everyone in a session needs game version **3.0.0**.

**Each player needs their own save.** A copy of someone else's save cannot join its original.

**Set it up.** In the launcher, open **Play together** and pick one:

| Choice | Use it for |
|---|---|
| Off | No Link Play. |
| Home network | The default. Everyone on the same Wi-Fi or network: hosts and visitors find each other by themselves. |
| Internet | Play over the internet. Type the address of a relay that you or a friend runs, or of the host. Every room there shows up in the game's **Visit a Friend** list: no room code. |

Changes apply the next time the game starts.

**In the game**, open the PC in your first house, then **Link Play** (it unlocks after Environment Level 2 in the Withered Wasteland) and pick **Local connection**. (**Online connection** is Nintendo's own service and does not work here.) The host picks **Invite Others to Visit**, the others **Visit a Friend**.

**Home network.** Everyone picks **Home network**; there is nothing to type. Cafe, hotel and guest Wi-Fi often keeps devices apart: there, play over the internet instead.

**Over the internet.** Everyone picks **Internet**. Everyone types the address of the same relay, a program that you or a friend runs (no relay is built in), and every room on it shows up in the game's **Visit a Friend** list. For a private room, say yes when the game asks to set a **Link Code**: only players who type it can join. The launcher can run one on your PC, and `PKPal --host` runs one on a server. **[The Link Play guide](link-play.md)** has the steps and what to check when it does not connect; [the full multiplayer page](multiplayer/README.md) has relays and ports. Nothing is encrypted: whoever runs the relay can read the game's traffic.

**Ports and firewall.** If a firewall runs on your device, let the game in on private networks. Windows asks about `pkp.exe` the first time you host: allow **Private networks**, and set your network to Private.

| Port | Who | Protocol |
|---|---|---|
| 11452 | everyone on the home network | TCP and UDP |
| 39660 | an internet host without a relay | TCP and UDP |
| 47610 | the relay | TCP, and UDP for the faster path |

**Visitors can build everywhere (experimental, off by default).** In the story areas the game puts visitors in Spectator Mode. This switch lets them use moves and items, pick up, place and build there. Every PKPal player needs the same switch, or the visit is refused. With consoles, turn it on: PKP2NX always has it on.

See [docs/multiplayer](multiplayer/README.md) for how it works and the `pkp.ini` keys.

**On Android.** Link Play is in the app's **Settings**, **Link Play**: **Home network** or **Internet**, as above. For the internet, type the relay's or the host's address with its port. Changes apply the next time the game starts.

## Common problems

- **The window is black, or the game stutters a lot, on the first launch.** The game makes some shaders while it runs. The launcher translates the ones it has seen before every start and again after you quit, so the first runs are rough and later ones are better. Give it a minute and keep playing. If the setup stopped half way, open the **Set up** page and press **Set up** to continue. It keeps finished work.
- **Windows says "Smart App Control blocked" the launcher, the setup or the game.** Smart App Control only runs programs that are digitally signed or already known to Microsoft, and it has no **Run anyway** button. The game (`pkp.exe`) is compiled on your own PC during setup, so it can never carry a signature. Turn Smart App Control off: **Windows Security**, **App & browser control**, **Smart App Control settings**, **Off**. On some Windows 11 versions it cannot be turned back on without resetting Windows, so read Windows' own message before you confirm. Then run `PKPal.exe` again and press **Set up** if it stopped.
- **The launcher says the game files are from an older version, or that the update is missing.** PKPal needs version 3.0.0. Update the game on your console, then dump it again with the update installed. Your saves are kept. The base game alone is not enough.
- **The launcher says it found no usable game files, or Set up says a file does not match.** Pick the folder that holds `base` and `updates` (for example `Game_v3.0.0`). Each needs `exefs` (`main`, `sdk`, `subsdk0`, `rtld`, `main.npdm`) and `romfs`. A file that does not match is damaged. Dump it again, or copy it again.
- **The launcher says the game data (romfs) is incomplete, or the game closed at start with "pkp.exe exited with code 4".** Your dumping tool wrote the update's `romfs` without the base game's files under it (an update only holds the files it changes). Keep the base game in the same dump (`base` next to `updates`, each with `exefs` and `romfs`) and pick the folder that holds both: the launcher adds the missing files from `base` itself. Then press **Set up** once more. Otherwise dump the game again with the update merged into the base game.
- **The launcher says the dump was copied in text mode.** You copied it with FTP in text mode, which damages `main`, `sdk` and `subsdk0`. Copy the `exefs` and `romfs` folders again with the transfer type set to **Binary** (FileZilla: Transfer, Transfer type, Binary).
- **Your dump is one file** (`.nsp`, `.xci`). The launcher takes the game as folders, or as a `.nup` or `.nx` package (an `.nx` made from extracted files or from a `.nup`, not straight from the `.nsp` or `.xci`). Extract the `.nsp` or `.xci` to folders with your dumping tool.
- **Setup stops with an error about a file that cannot be opened or removed.** Put the folder somewhere plain, like `C:\PKPal`, not in a folder that OneDrive syncs. Your antivirus may be scanning the files it is building: wait for it, or allow the folder. **Open setup log** shows where it stopped.
- **Set up warns before it starts.** It checks free disk space (about 14 GB), Vulkan, memory and the processor first. On an Intel 13th or 14th generation desktop CPU, update the BIOS before you set up: without Intel's fix these CPUs can crash under long full load. If the PC gets hot or hard to use while it builds, tick **Use fewer cores**.
- **Low frame rate, or a blurry picture.** The picture size is fixed when the game starts. It is the size of the window or screen at that moment (**Settings**, **Display**).
  - Start in **Borderless** on a 4K screen and the game draws at 4K. That is heavy. Lower **Render scale**.
  - Start **Windowed** (1280x720 by default) and press Alt+Enter, and the picture stays 720p, scaled up. Set **Window mode** before you press **Play**.
  - Set **Frame rate limit** to what your screen can show.
- **Link Play: the visitor cannot find the host.** Check that both picked the same choice on the Play together page, that the host started the game and picked **Invite Others to Visit**, that the firewall lets the game in (on Windows: `pkp.exe` on Private networks), and that the network is Private. Cafe, hotel and guest Wi-Fi that keeps devices apart blocks play on the network for everyone: use **Internet**. Over the internet, check that everyone typed the same address. Changes on the Play together page apply the next time the game starts.
- **Link Play: the connection is refused.** The players do not match. Everyone needs game version 3.0.0, the same release and the same **Visitors can build everywhere** switch.
- **Link Play: "Communication error" (9005) when you visit.** You are both playing copies of the same save, so both have the same player ID. Each player needs their own save.
- **The controller is not detected.** Open the game with F1 and look at the **Gamepad** line on the Controls page. It says "No gamepad open" when the game sees none. On Windows, plug a Nintendo USB controller in before you press **Play**: one plugged in later is seen after the next start. Connect it before you press **Play**, then try the other cable or port. Close other programs that may be holding the pad.

**On Android:**
- **The picture is black on a phone with an Adreno GPU.** The phone's own driver shows a black picture in this game. In the app's **Settings**, **GPU driver**, choose **Use the included Turnip driver**. If the game no longer starts or looks wrong with a driver, choose **Use the system driver** there.
- **The phone has less than 12 GB of memory** (8 GB phones, for example). The app uses a low memory profile: lower shadow and texture sizes, a lower output resolution, and about 5 GB of free storage as extra memory for the game. With less free storage than that, the game starts without it and may be less stable: Home says so. Free some space for the best results.
- **The phone gets hot, or the frame rate drops after a while.** Phones slow down when they get hot. Lower **Resolution** in the game's **Settings**, **Display** (it changes at once), or the **Frame Rate Limit**. Set the frame rate counter's **Counter Detail** to **Full** to see how hot the phone is and how busy the GPU and CPU are. The build and the shader translation are long, heavy jobs: keep the phone plugged in and somewhere cool, and the app warns when it gets warm.
- **The build stopped when the app was closed by the system.** Open the app and press **Continue building**: finished work is kept.
- **Game files will not work.** The **Game files** step says what is wrong (an older version, the base game without the update, files missing or damaged while copying) and how to fix it, as on PC. Each of `base` or `updates/<version>` needs `exefs` and `romfs`. **Show details** lists what is missing.

If it is none of these, see [Reporting problems](#reporting-problems).

## Where your saves, logs and settings are

All of these are in the game folder: the folder of the launcher (on macOS, `Application Support`), unless you chose another one in **Settings**.

| What | Where |
|---|---|
| Saves | `save` (**Settings** can point it elsewhere) |
| Settings | `pkp.ini` and `controls.ini` (F1 in game writes `controls.ini`) |
| Log | `pkp.log`, written on every start from the launcher. A crash also writes `pkp_crash.txt`, `pkp_freeze.txt` or `pkp_fatal.txt`. |
| Translated shaders | `shader_cache` (about 9 GB) |
| Build files | `build` (the setup's work folder) |
| Unpacked `.nup` or `.nx` | `nup_dump`, if you picked a `.nup` or `.nx` (its add-ons, if any, in `nup_dump/aoc`) |
| Launcher settings | `launcher.json` in `~/.config/io.github.jerbanpls.pkpal` on Linux, `%APPDATA%\io.github.jerbanpls.pkpal` on Windows, `~/Library/Application Support/io.github.jerbanpls.pkpal` on macOS |

**On Android** they are in `/sdcard/PKPal` (the phone's internal storage, folder `PKPal`):

| What | Where |
|---|---|
| Saves | `save`. **Saves** on Home exports them as a zip for a PC, or imports a zip of a save folder from a PC. One player's save goes to the player chosen under **Players**; the other players keep theirs. |
| Settings | `pkp.ini` and `controls.ini`. The touch controls' settings and layout are kept inside the app. |
| Log | `logs/pkp.log`. **Logs** on Home shows the latest logs and can share them or save a copy. |
| Translated shaders | `shader_cache` (about 6.6 GB) |
| Build files | `build` (the build's work folder) |
| Copied game files | `dump`, only if the app copied your dump. Otherwise it reads your dump where it is. |
| Built game and GPU driver | inside the app, removed when it is uninstalled |

**Storage** on Home shows what each takes and can delete the build files, the shader cache, a copied dump or the saves.

Never attach game files, the `build` or `shader_cache` folders, or saves to an issue. `pkp.log` is enough.

## Reporting problems

Questions and bugs: [open an issue](https://github.com/jerbanpls/pkpal/issues/new/choose) with `pkp.log` from the session where it happened and your GPU. On Linux, add your distribution and the device. On Android, add the chipset, the Android version and the GPU driver, and share the log from **Logs** in the app. For problems with Set up, attach `setup.log` too (see [Where your saves, logs and settings are](#where-your-saves-logs-and-settings-are)).
