#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Stops a Linux or macOS package that holds anything from a game dump, a shader cache made from the game, a save or a key. The same rule
# as in make-release.ps1 for Windows.
#
#   launcher/scripts/check-package.sh <package folder>
set -eu
pkg=${1:?usage: check-package.sh <package folder>}
bad=$(find "$pkg" \( -name '*.nso' -o -name '*.nro' -o -name '*.nca' -o -name '*.nsp' -o -name '*.xci' -o -name '*.nup' -o -name '*.spv' \
    -o -name '*.keys' -o -name '*.bin' -o -name exefs -o -name romfs -o -name shader_cache -o -name save -o -name saves -o -name main \
    -o -name pkp -o -name pkp.exe -o -name pkp.ini -o -path '*/updates/*' \) ! -path '*/recomp/games/pkp' ! -path '*/tools/linux/zig/lib/*')
[ -z "$bad" ] || { echo "game-derived or private files in the package:" >&2; echo "$bad" >&2; exit 1; }
