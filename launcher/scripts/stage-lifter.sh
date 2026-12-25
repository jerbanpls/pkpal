#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Puts the lifter into a package's tools/build folder (Linux and macOS; make-release.ps1 does it for Windows).
#
#   launcher/scripts/stage-lifter.sh <package's tools/build>
set -eu
dest=${1:?usage: stage-lifter.sh <tools/build dir>}
repo=$(cd "$(dirname "$0")/../.." && pwd)
mkdir -p "$dest"
# only what Set up uses, the same files as on Windows: the documents and scripts for developers stay in the source
for f in LICENSE nxrecomp include/nxrecomp games/pkp/CMakeLists.txt games/pkp/config.py games/pkp/main.sites games/pkp/sdk.sites; do
    mkdir -p "$dest/recomp/$(dirname "$f")"
    cp -R "$repo/recomp/$f" "$dest/recomp/$f"
done
find "$dest/recomp" -name __pycache__ -type d -prune -exec rm -rf {} +
# what the package ships under tools/build/recomp: pkp_build.py stamps a build by these files only, so a file an older release
# left in an updated install (an update never removes one) does not change the stamp
(cd "$dest/recomp" && find . -type f ! -name '*.pyc' | sed 's|^\./||' | LC_ALL=C sort) > "$dest/recomp.files"
