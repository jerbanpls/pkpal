#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Packs the Linux release from what was built in this checkout: the launcher, the runtime and all that Set up needs (the lifter, the SDK
# sources, the shader translator, Zig, Python). It downloads nothing and holds no game code: the player's PC builds pkp from their dump.
#
#   launcher/scripts/make-linux.sh <out dir> [version]
#
# Needs, each made as in .github/workflows/release.yml:
#   launcher/target/release/pkpal            cargo build --release --locked -p pkpal
#   build/rtdll/libpkp_rt.so                 the runtime (game-build, PKP_RT_DLL=ON PKP_RELEASE=ON)
#   build/harness                            the shader translator (tools/shaders/harness, dotnet publish -r linux-x64)
#   build/parts                              fetch_parts.py linux-x64: Zig, and Python with lz4 and capstone
#   build/licenses/THIRD_PARTY_CRATES.txt    cargo about (launcher/about.toml)
#   build/pgo-tools/linux-x64                optional: the optimized build's profile tools (build-pgo-tools.sh)
#   python3 with Pillow, for the keyboard and mouse icons
# LAUNCHER, RT, HARNESS and PARTS name other places for the first four.
#
# One archive, also left unpacked in <out dir>: PKPal-<v>-linux-x86_64.tar.gz with the folder PKPal-<v>/ and the program PKPal in it
# (the names the launcher's update looks for: care/update.rs).
set -eu
out=${1:?usage: make-linux.sh <out dir> [version]}
repo=$(cd "$(dirname "$0")/../.." && pwd)
version=${2:-$(sed -nE 's/^version = "([^"]+)".*/\1/p' "$repo/launcher/app/Cargo.toml" | head -1)}
launcher=${LAUNCHER:-$repo/launcher/target/release/pkpal}
rt=${RT:-$repo/build/rtdll/libpkp_rt.so}
harness=${HARNESS:-$repo/build/harness}
parts=${PARTS:-$repo/build/parts}
name="PKPal-$version"
pkg="$out/$name"

need() { [ -f "$1" ] || { echo "no $2 at $1" >&2; exit 1; }; }
need "$launcher" "launcher (cargo build --release -p pkpal)"
need "$rt" "runtime (cmake -DPKP_RT_DLL=ON, target pkp_rt)"
# a win-x64 publish has spirv_harness.exe and no spirv_harness, which this catches
need "$harness/spirv_harness" "shader translator (dotnet publish -r linux-x64)"
need "$parts/tools/linux/zig/zig" "Zig (fetch_parts.py linux-x64)"
need "$parts/tools/linux/python/bin/python3" "Python (fetch_parts.py linux-x64)"
# the version is compiled into the launcher and compared with the releases' by the update check
grep -qF "version = \"$version\"" "$repo/launcher/app/Cargo.toml" || { echo "launcher/app/Cargo.toml does not say version $version" >&2; exit 1; }

rm -rf "$pkg"
mkdir -p "$pkg/tools/build/sdk/kbm_icons" "$pkg/tools/build/sdk/fonts" "$pkg/tools/build/pgo" "$pkg/tools/shaders" "$pkg/assets" "$pkg/licenses"

# the programs, and the third-party files, already in the package's layout
install -m 755 "$launcher" "$pkg/PKPal"
install -m 755 "$rt" "$pkg/libpkp_rt.so"
install -m 755 "$rt" "$pkg/tools/build/sdk/libpkp_rt.so"
cp -R "$parts/." "$pkg/"

# the build kit: what pkp_build.py runs from tools/build
cp "$repo/game-build/release_b/pkp_build.py" "$repo/game-build/release_b/pkp_guard.py" "$repo/game-build/release_b/zig_libs.py" "$repo/game-build/release_b/dump_hashes.json" "$pkg/tools/build/"
cp "$repo/game-build/src/pkp_stub.cpp" "$repo/game-build/src/pkp_rt_api.h" "$pkg/tools/build/sdk/"
# the optimized build (pkp_build.py --optimize) with its profile tools
for f in pkp_pgo.py profile_writer.cpp session.nxs; do
    cp "$repo/game-build/release_b/pgo/$f" "$pkg/tools/build/pgo/$f"
done
pgo_tools="$repo/build/pgo-tools/linux-x64"
if [ -f "$pgo_tools/llvm-profdata" ] && [ -f "$pgo_tools/libclang_rt.profile.a" ]; then
    mkdir -p "$pkg/tools/build/pgo/tools"
    install -m 755 "$pgo_tools/llvm-profdata" "$pkg/tools/build/pgo/tools/llvm-profdata"
    install -m 644 "$pgo_tools/libclang_rt.profile.a" "$pkg/tools/build/pgo/tools/libclang_rt.profile.a"
fi
sh "$repo/launcher/scripts/stage-lifter.sh" "$pkg/tools/build"

# the shader pipeline: the extractor and the translator with its own .NET runtime
cp "$repo/tools/shaders/ampere/extract_corpus.py" "$pkg/tools/shaders/"
cp -R "$harness" "$pkg/tools/harness"
rm -f "$pkg/tools/harness/"*.pdb
chmod 755 "$pkg/tools/harness/spirv_harness"   # the launcher runs it itself; an artifact of a workflow carries no modes

# what the game reads next to pkp: the keyboard and mouse icons and the shared font (pkp_build.py copies both), and the button icons
python3 "$repo/tools/kbm_icons.py" >/dev/null
cp "$repo/work/assets/kenney_input_prompts/Keyboard & Mouse/Default/"*.png "$pkg/tools/build/sdk/kbm_icons/"
cp "$repo/runtime/assets/fonts/DejaVuSans.ttf" "$pkg/tools/build/sdk/fonts/"
cp -R "$repo/runtime/assets/prompts" "$pkg/assets/prompts"

# licences and documents
sh "$repo/launcher/scripts/stage-licenses.sh" "$pkg/licenses" "$repo/build/licenses/THIRD_PARTY_CRATES.txt"
cp "$repo/LICENSE" "$pkg/LICENSE.txt"
cp "$repo/CHANGELOG.md" "$pkg/CHANGELOG.txt"
sed -e "s/@VERSION@/$version/g" -e "s/@LAUNCHER@/PKPal/g" "$repo/game-build/release_b/README.linux.txt" > "$pkg/README.txt"
# what RecompLauncher reads at the top of a release (its docs/DEVELOPERS.md): which file to start, the saves to back up
cp "$repo/game-build/release_b/recomplauncher.json" "$pkg/recomplauncher.json"

sh "$repo/launcher/scripts/check-package.sh" "$pkg"
# no names of the building PC's user in the archive
tar -C "$out" --sort=name --owner=0 --group=0 --numeric-owner -czf "$out/$name-linux-x86_64.tar.gz" "$name"
echo "built $out/$name-linux-x86_64.tar.gz"
