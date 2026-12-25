#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# libbloodframe.so, the frame generation library of the Android app (arm64 only), from pinned source. The app loads it only while
# frame generation is on; it reads the shaders from the player's own Lossless.dll and carries none. The MAKO-FG back end of the
# same project is left out: its model is for non-commercial use only (game-build/bloodframe/CMakeLists.txt).
#
#   game-build/scripts/build-bloodframe.sh <out folder>       writes libbloodframe.so and bb_lsfg.h
#
# Needs cmake, ninja, curl, git and ANDROID_NDK_HOME. Licences: runtime/THIRD_PARTY_NOTICES.md.
set -euo pipefail
mkdir -p "${1:?usage: build-bloodframe.sh <out folder>}"
out=$(cd "$1" && pwd)
here=$(cd "$(dirname "${BASH_SOURCE[0]}")/../bloodframe" && pwd)
ndk=${ANDROID_NDK_HOME:?set ANDROID_NDK_HOME (NDK r28c)}
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

fetch() {   # <owner/repo> <commit> <sha256> <folder>: the archive of one exact commit, checked, unpacked
    curl -fsSL --retry 5 --retry-delay 15 -o "$work/src.tar.gz" "https://github.com/$1/archive/$2.tar.gz"
    local have
    have=$({ sha256sum "$work/src.tar.gz" 2>/dev/null || shasum -a 256 "$work/src.tar.gz"; } | cut -d' ' -f1)
    [ "$have" = "$3" ] || { echo "error: $1 $2: not the pinned file ($have)" >&2; exit 1; }
    mkdir -p "$4"
    tar -xzf "$work/src.tar.gz" -C "$4" --strip-components=1
}
fetch ducvd89/bloodframe 2eff8c871a7dadc59dc42afd2ebaac9b6c4def79 5f5137bf6bef0cba8bbeedb8e4247f5cd265df12d85fa7d4e1e266849caaa2d8 "$work/src"
# the two submodules this build uses, at the commits the one above names
fetch trailofbits/pe-parse 31ac5966503689d5693cd9fb520bd525a8710e17 5b5f4c69b9a8868d22e2b72cfa92ecb10cfe8d5c52af2228bc4aadfb23745eda "$work/src/thirdparty/pe-parse"
fetch zeux/volk be3dbd49bf77052665e96b6c7484af855e7e5f67 295d6de2bccb4e46f77d4173ba42c9513a66623071e80ceb597e9d95de73cc32 "$work/src/thirdparty/volk"

(cd "$work/src" && GIT_CEILING_DIRECTORIES=$work git apply "$here"/patches/*.patch)

cmake -S "$here" -B "$work/build" -G Ninja -DBLOODFRAME_SRC="$work/src" -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_TOOLCHAIN_FILE="$ndk/build/cmake/android.toolchain.cmake" -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=android-30 \
    -DANDROID_STL=c++_shared -DANDROID_SUPPORT_FLEXIBLE_PAGE_SIZES=ON
cmake --build "$work/build" --target bloodframe -j"${JOBS:-4}"
cp "$work/build/libbloodframe.so" "$work/src/android/bb_lsfg.h" "$out/"
test -s "$out/libbloodframe.so"
