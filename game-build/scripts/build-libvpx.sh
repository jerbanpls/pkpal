#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# libvpx's VP9 and VP8 decoders as a static library, for the movies (runtime/cmake/media_deps.cmake, -DNXRT_LIBVPX_ROOT=<out>).
# Windows takes the same library from vcpkg; vcpkg's Android build of it has no NEON, so these three are built from the pinned source.
#
#   game-build/scripts/build-libvpx.sh <linux-x64 | macos-arm64 | android-arm64> <out folder>
#
# Needs make, perl and curl; linux-x64 also nasm, android-arm64 also ANDROID_NDK_HOME. Licence: runtime/THIRD_PARTY_NOTICES.md.
set -euo pipefail
version=1.16.0
sha256=7a479a3c66b9f5d5542a4c6a1b7d3768a983b1e5c14c60a9396edc9b649e015c
system=${1:?usage: build-libvpx.sh <system> <out folder>}
mkdir -p "${2:?usage: build-libvpx.sh <system> <out folder>}"
out=$(cd "$2" && pwd)
case "$system" in
    linux-x64)   target=(--target=x86_64-linux-gcc --as=nasm) ;;
    macos-arm64) target=(--target=arm64-darwin22-gcc --extra-cflags=-mmacosx-version-min=13.0) ;;   # the floor in runtime/CMakeLists.txt
    android-arm64)
        ndk=${ANDROID_NDK_HOME:?set ANDROID_NDK_HOME (NDK r28c)}/toolchains/llvm/prebuilt/linux-x86_64/bin
        export CC=$ndk/aarch64-linux-android30-clang CXX=$ndk/aarch64-linux-android30-clang++
        export LD=$CC AS=$CC AR=$ndk/llvm-ar NM=$ndk/llvm-nm RANLIB=$ndk/llvm-ranlib STRIP=$ndk/llvm-strip
        target=(--target=arm64-android-gcc --enable-runtime-cpu-detect) ;;
    *) echo "error: unknown system $system" >&2; exit 1 ;;
esac
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
curl -fsSL --retry 5 --retry-delay 15 -o "$work/src.tar.gz" "https://github.com/webmproject/libvpx/archive/refs/tags/v$version.tar.gz"
have=$({ sha256sum "$work/src.tar.gz" 2>/dev/null || shasum -a 256 "$work/src.tar.gz"; } | cut -d' ' -f1)
[ "$have" = "$sha256" ] || { echo "error: libvpx $version: not the pinned file ($have)" >&2; exit 1; }
mkdir "$work/src" "$work/build"
tar -xzf "$work/src.tar.gz" -C "$work/src" --strip-components=1
cd "$work/build"
../src/configure "${target[@]}" --prefix="$out" --enable-static --disable-shared --enable-pic --disable-examples --disable-tools \
    --disable-docs --disable-unit-tests --disable-vp8-encoder --disable-vp9-encoder
make -j"${JOBS:-4}"
make install
test -s "$out/lib/libvpx.a" && test -s "$out/include/vpx/vp8dx.h"
