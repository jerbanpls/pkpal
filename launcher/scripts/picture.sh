#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 PKPal contributors
# A picture of the launcher's window without a window on anybody's desktop: a screen in memory (Xvfb), Mesa's software OpenGL, no sound.
#   CARGO_TARGET_DIR=... launcher/scripts/picture.sh OUT.png [1280x800] [dark|light] [language] [game=FOLDER] [up|down|...|press|back|prev|next|mouse|wait ...]
set -eu
here=$(cd "$(dirname "$0")/.." && pwd)
cd "$here"
[ $# -ge 1 ] || { sed -n '4,5p' "$0"; exit 2; }
out=$(realpath -m "$1"); shift
cargo build --quiet --example picture
program=${CARGO_TARGET_DIR:-$here/target}/debug/examples/picture
scratch=$(mktemp -d)
number=$scratch/number
# a build box often lacks this one library of the window's keyboard; the system around the box has it
for lib in libxkbcommon-x11.so.0 libxcb-xkb.so.1; do
    [ -e /usr/lib64/$lib ] || [ ! -e /run/host/usr/lib64/$lib ] || ln -s /run/host/usr/lib64/$lib "$scratch/$lib"
done
# only Mesa: another driver of this PC may not work without a real screen, and Xvfb loads them too
mesa=/usr/share/glvnd/egl_vendor.d/50_mesa.json
[ ! -e $mesa ] || export __EGL_VENDOR_LIBRARY_FILENAMES=$mesa __GLX_VENDOR_LIBRARY_NAME=mesa
Xvfb -displayfd 3 -screen 0 1920x1200x24 -nolisten tcp 3>"$number" 2>/dev/null &
screen=$!
trap 'kill $screen 2>/dev/null; rm -rf "$scratch"' EXIT
for _ in $(seq 50); do [ -s "$number" ] && break; sleep 0.1; done
[ -s "$number" ] || { echo "Xvfb did not start"; exit 1; }
# no way to the real desktop, its pads' Game Mode or its session bus
env -u WAYLAND_DISPLAY -u WAYLAND_SOCKET -u GAMESCOPE_WAYLAND_DISPLAY -u XDG_CURRENT_DESKTOP -u DBUS_SESSION_BUS_ADDRESS \
    LD_LIBRARY_PATH="$scratch${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}" DISPLAY=":$(cat "$number")" LIBGL_ALWAYS_SOFTWARE=1 GALLIUM_DRIVER=llvmpipe timeout 60 "$program" "$out" "$@"
echo "$out"
