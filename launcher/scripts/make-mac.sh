#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Packs the macOS release: a zip with the folder PKPal-<v>/ that holds PKPal.app and README.txt. The tools lie inside the app, because
# macOS starts a downloaded app from a hidden copy where nothing lies beside it (platform/macos.rs). Signed for this machine's own use
# only (ad hoc: an app with resources and no seal over them is called damaged), not notarized: README.txt has the one-time Open Anyway.
# No game code: the player's Mac builds pkp from their own dump.
#
#   launcher/scripts/make-mac.sh <folder with pkpal> <payload dir> [version]
#
# Needs cargo build --release -p pkpal, make-payload.sh's folder, the runtime dylib in work/build/rtb (PKP_RT_DLL=ON) and
# work/licenses/THIRD_PARTY_CRATES.txt. Runs on macOS only (sips, codesign, ditto). The zip lands in <folder with pkpal>.
set -eu
here=$(cd "${1:?usage: make-mac.sh <folder with pkpal> <payload dir> [version]}" && pwd)
payload=$(cd "${2:?usage: make-mac.sh <folder with pkpal> <payload dir> [version]}" && pwd)
repo=$(cd "$(dirname "$0")/../.." && pwd)
version=${3:-$(sed -nE 's/^version = "([^"]+)".*/\1/p' "$repo/launcher/app/Cargo.toml" | head -1)}
name="PKPal-$version"
dylib="$repo/work/build/rtb/libpkp_rt.dylib"

[ -f "$here/pkpal" ] || { echo "no launcher at $here/pkpal (cargo build --release -p pkpal)" >&2; exit 1; }
[ -d "$payload/tools/build" ] || { echo "no payload at $payload (launcher/scripts/make-payload.sh)" >&2; exit 1; }
[ -f "$dylib" ] || { echo "no runtime dylib at $dylib (cmake --build --target pkp_rt)" >&2; exit 1; }

stage=$(mktemp -d)
trap 'rm -rf "$stage"' EXIT
root="$stage/$name"
app="$root/PKPal.app/Contents"
mkdir -p "$app/MacOS" "$app/Resources" "$root/licenses"
install -m 755 "$here/pkpal" "$app/MacOS/PKPal"
cp -R "$payload/tools" "$app/Resources/tools"
cp -R "$payload/assets" "$app/Resources/assets"
# a payload that came back through an artifact has no modes, and the launcher runs these two itself
chmod 755 "$app/Resources/tools/harness/spirv_harness" "$app/Resources/tools/macos/python/bin/python3"
install -m 755 "$dylib" "$app/Resources/tools/build/sdk/libpkp_rt.dylib"
find "$app" -name __pycache__ -type d -prune -exec rm -rf {} +
sips -s format icns "$repo/launcher/app/assets/icons/leaf-256.png" --out "$app/Resources/PKPal.icns" >/dev/null
# CFBundleShortVersionString takes numbers only
cat > "$app/Info.plist" <<PLIST
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
    <key>CFBundleIdentifier</key><string>io.github.jerbanpls.pkpal</string>
    <key>CFBundleName</key><string>PKPal</string>
    <key>CFBundleExecutable</key><string>PKPal</string>
    <key>CFBundleIconFile</key><string>PKPal</string>
    <key>CFBundlePackageType</key><string>APPL</string>
    <key>CFBundleShortVersionString</key><string>${version%%-*}</string>
    <key>CFBundleVersion</key><string>${version%%-*}</string>
    <key>LSMinimumSystemVersion</key><string>13.0</string>
    <key>NSHighResolutionCapable</key><true/>
</dict>
</plist>
PLIST

# licences and documents
cp "$payload/licenses/"* "$root/licenses/"
sh "$repo/launcher/scripts/stage-licenses.sh" "$root/licenses" "$repo/work/licenses/THIRD_PARTY_CRATES.txt"
cp "$repo/LICENSE" "$root/LICENSE.txt"
cp "$repo/CHANGELOG.md" "$root/CHANGELOG.txt"
sed -e "s/@VERSION@/$version/g" "$repo/game-build/release_b/README.macos.txt" > "$root/README.txt"

sh "$repo/launcher/scripts/check-package.sh" "$root"
xattr -cr "$root" 2>/dev/null || true   # an artifact leaves com.apple.provenance on the files
codesign --force --sign - "$root/PKPal.app"
codesign --verify --strict "$root/PKPal.app"
zip="$here/$name-macos-aarch64.zip"
rm -f "$zip"
ditto -c -k --sequesterRsrc --keepParent "$root" "$zip"
echo "built $zip"
