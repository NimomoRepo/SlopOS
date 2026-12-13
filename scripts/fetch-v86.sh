#!/bin/sh
# Fetch the pinned v86 emulator (BSD-2-Clause) and its BIOS images
# (SeaBIOS + VGABIOS, LGPL) used by the website's in-browser demo.
set -eu
V86_VERSION=0.5.494
V86_COMMIT=3d290f2fcdde31e41a70374fc87fc6ba19bc6849
OUT=${1:-build/v86}
[ -f "$OUT/.done-$V86_VERSION" ] && exit 0
rm -rf "$OUT" && mkdir -p "$OUT"
TMP=$(mktemp -d)
(cd "$TMP" && npm pack --silent "v86@$V86_VERSION" >/dev/null && tar xzf v86-*.tgz)
cp "$TMP/package/build/libv86.js" "$TMP/package/build/v86.wasm" "$TMP/package/LICENSE" "$OUT/"
for f in seabios.bin vgabios.bin; do
    curl -sSfL -o "$OUT/$f" "https://raw.githubusercontent.com/copy/v86/$V86_COMMIT/bios/$f"
done
rm -rf "$TMP"
touch "$OUT/.done-$V86_VERSION"
