#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Stages the tools folder of the macOS app, all but the runtime dylib, which only macOS can build: the lifter, the SDK sources, the
# builder, the self-contained shader translator, Python, MoltenVK and the assets the game reads. It runs on any host, so the release
# workflow does this on a Linux runner and the macOS runner only compiles, packs and signs.
#
#   launcher/scripts/make-payload.sh <out dir> [harness dir] [moltenvk dir] [parts dir]
#
# harness dir:  a self-contained osx-arm64 publish of tools/shaders/harness
#               (dotnet publish tools/shaders/harness -c Release -r osx-arm64 --self-contained -o <dir>)
# moltenvk dir: a MoltenVK macOS distribution: libMoltenVK.dylib and LICENSE (MoltenVK-macos.tar from its releases)
# parts dir:    fetch_parts.py macos-arm64: Python with lz4 and capstone, and their licence texts
set -eu
out=${1:?usage: make-payload.sh <out dir> [harness dir] [moltenvk dir] [parts dir]}
repo=$(cd "$(dirname "$0")/../.." && pwd)
harness=${2:-$repo/work/harness}
moltenvk=${3:-$repo/work/moltenvk}
parts=${4:-$repo/work/parts}

[ -d "$harness" ] || { echo "no shader translator at $harness (dotnet publish -r osx-arm64)" >&2; exit 1; }
[ -f "$moltenvk/libMoltenVK.dylib" ] || { echo "no libMoltenVK.dylib in $moltenvk" >&2; exit 1; }
[ -f "$parts/tools/macos/python/bin/python3" ] || { echo "no Python in $parts (fetch_parts.py macos-arm64)" >&2; exit 1; }

# The game folder (pkp, pkp.ini, shader_cache, saves) is made by Set up in Application Support, never inside the app
# (platform/macos.rs). No Zig: Apple's clang of the Command Line Tools builds the game.
mkdir -p "$out/tools/build/sdk/kbm_icons" "$out/tools/build/sdk/fonts" "$out/tools/harness" "$out/assets"
cp -R "$parts/." "$out/"
cp "$repo/game-build/release_b/pkp_build.py" "$repo/game-build/release_b/pkp_guard.py" "$repo/game-build/release_b/dump_hashes.json" "$out/tools/build/"
sh "$repo/launcher/scripts/stage-lifter.sh" "$out/tools/build"
# The shader pipeline: the extractor and the translator with its own .NET runtime
cp "$repo/tools/shaders/ampere/extract_corpus.py" "$out/tools/"
cp -R "$harness/." "$out/tools/harness/"
rm -f "$out/tools/harness/"*.pdb
cp "$repo/game-build/src/pkp_stub.cpp" "$repo/game-build/src/pkp_rt_api.h" "$repo/runtime/cmake/guest_segment.py" "$out/tools/build/sdk/"
# macOS has no Vulkan loader of its own: MoltenVK ships with the package (with its licence) and Set up copies it next to pkp,
# which is where volk looks for libvulkan.1.dylib.
cp "$moltenvk/libMoltenVK.dylib" "$out/tools/build/sdk/libvulkan.1.dylib"
cp "$moltenvk/LICENSE" "$out/tools/build/sdk/LICENSE-MoltenVK.txt"
# What the game reads next to pkp: the keyboard and mouse icons, the font and the button icons
python3 "$repo/tools/kbm_icons.py" >/dev/null
cp "$repo/work/assets/kenney_input_prompts/Keyboard & Mouse/Default/"*.png "$out/tools/build/sdk/kbm_icons/"
cp "$repo/runtime/assets/fonts/DejaVuSans.ttf" "$out/tools/build/sdk/fonts/"
cp -R "$repo/runtime/assets/prompts" "$out/assets/prompts"

echo "staged the payload in $out"
