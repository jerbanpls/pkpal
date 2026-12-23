# NixOS

PKPal has a `flake.nix` for `x86_64-linux` with the launcher and its tools as a package, and a development shell.

## Running on NixOS

Ensure Vulkan is enabled in your system configuration (`hardware.graphics.enable = true` for Mesa/AMD/Intel or the NVIDIA proprietary driver), then run this in a copy of this repository:

```sh
nix run .
```

The flake offers it as `packages.x86_64-linux.default`.

### How the package works

**Set up** compiles the game (`pkp`) with the standard Linux dynamic linker path (`/lib64/ld-linux-x86-64.so.2`), so the launcher runs in a `buildFHSEnv`:

- PKPal works in `${XDG_DATA_HOME:-$HOME/.local/share}/pkpal`. The program is copied there at start, because it looks for its tools in the folder it lies in. The runtime, `tools/` and `assets/prompts/` are links into the store.
- Zig, and Python with lz4 and capstone, are the same pinned files as in the release packages (`game-build/scripts/fetch_parts.py`).
- The game, your settings and your saves are written to the same folder, never to the store.
- Update with the repository (`git pull`, then `nix run .` again), not with the launcher's Update button.

## Developing on NixOS

Enter the development shell from a checkout:

```sh
nix develop
```

The shell includes CMake, Ninja, Clang, lld, Vulkan headers/loader/validation layers, glslang, SDL3 system dependencies, Rust (`cargo`, `clippy`, `rustfmt`), Python 3 (`capstone`, `lz4`, `pillow`), .NET 10 SDK, and Zig.

Build the runtime (`nxrt`) and graphics demo:

```sh
cmake -S runtime -B build/linux -G Ninja -DCMAKE_BUILD_TYPE=Release -DNXRT_BUILD_GAMES=OFF
cmake --build build/linux -j
```

Build and check the launcher:

```sh
cd launcher
cargo build --release
env -u NXRT_FS_SAVE_DIR cargo test
```
