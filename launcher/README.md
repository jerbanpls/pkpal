# PKPal's launcher

One program, `PKPal`: it takes the player's own game files, builds the game from them on their device (**Set up**), starts it and looks after
their saves. It ships no game file and never changes the player's.

| Folder | What |
|---|---|
| `app/` | the launcher: a Rust program with an egui window, no web view. How it is built up: [`app/ARCHITECTURE.md`](app/ARCHITECTURE.md) |
| `i18n/` | its texts, one file per language; `en.json` is the original |
| `relay/` | the Link Play relay, used by the launcher and as a server program: [`relay/README.md`](relay/README.md) |
| `scripts/` | the Linux and macOS packages, and `picture.sh` for a picture of the window without a screen |
| `cloud-gateway/`, `world-relay/` | server programs of their own; the launcher does not use them |

The options for a terminal are in [`docs/command-line.md`](../docs/command-line.md), its connections in [`PRIVACY.md`](../PRIVACY.md).

## Build

Needs Rust; on Linux also `pkg-config` and libudev's headers (`libudev-dev`). From this folder:

    cargo build --release --locked -p pkpal        # target/release/pkpal
    env -u NXRT_FS_SAVE_DIR cargo test             # the variable may name a folder with real saves

Alone, the program opens but cannot set up a game: it looks for its tools in the folder it lies in (`tools/`, on macOS inside the app). The
packages bring them: `scripts/make-linux.sh`, `scripts/make-mac.sh` and `game-build/scripts/make-release.ps1` say at their top what each
needs, and `.github/workflows/release.yml` makes all of them.

## What a package holds

    PKPal                      the launcher
    libpkp_rt.so               the runtime (pkp_rt.dll on Windows)
    tools/build                the build script, the lifter, the SDK sources
    tools/linux/zig, python    the compiler, and Python with lz4 and capstone; pinned in game-build/scripts/fetch_parts.py
    tools/harness              the shader translator
    tools/shaders              the script that finds the shaders in the game files
    assets, licenses           button icons, licences

Set up adds the game beside them: `pkp`, `pkp.ini`, `controls.ini`, `build/`, `shader_cache/` and `save/`. A package that
holds any of these is refused (`scripts/check-package.sh`).
