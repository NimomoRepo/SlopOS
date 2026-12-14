#!/bin/sh
# Build the SlopOS Linux kernel (i386) from source.
# usage: build-linux.sh <out-dir>     (produces <out-dir>/bzImage)
# The source tarball (Ubuntu's copy of the upstream release) is checked against its sha256.
set -eu
VER=6.17
SHA=a5623ec5af79da8807e1467e43a1888461c7a445fb1e17533fe45f0fdf4394e3
URL=https://archive.ubuntu.com/ubuntu/pool/main/l/linux/linux_6.17.0.orig.tar.gz
OUT=$(mkdir -p "$1" && cd "$1" && pwd)
HERE=$(cd "$(dirname "$0")/.." && pwd)
FRAG="$HERE/scripts/linux.config-fragment"
# the stamp holds a hash of the inputs (not mtimes: a fresh checkout or a CI cache restore resets those)
KEY=$(cat "$FRAG" "$0" | sha256sum | cut -c1-16)
[ -f "$OUT/bzImage" ] && [ "$(cat "$OUT/bzImage.stamp" 2>/dev/null)" = "$KEY" ] && { echo "linux: up to date"; exit 0; }

WORK="$OUT/src"
mkdir -p "$WORK"
TAR="$WORK/linux-$VER.tar.gz"
if [ ! -f "$TAR" ]; then
    if [ -n "${LINUX_TARBALL:-}" ]; then cp "$LINUX_TARBALL" "$TAR.part"
    else echo "linux: downloading $VER (~250 MB)"; curl -sfL -o "$TAR.part" "$URL"; fi
    mv "$TAR.part" "$TAR"
fi
if [ ! -d "$WORK/linux-$VER" ]; then
    echo "$SHA  $TAR" | sha256sum -c - >/dev/null
    tar xzf "$TAR" -C "$WORK"
fi
cd "$WORK/linux-$VER"
make -s ARCH=i386 tinyconfig >/dev/null
scripts/kconfig/merge_config.sh -m -O . .config "$FRAG" >/dev/null
make -s ARCH=i386 olddefconfig >/dev/null
# every option we asked for must have survived olddefconfig
missing=0
grep '^CONFIG_.*=[ym]$' "$FRAG" | while read -r want; do
    grep -qx "$want" .config || { echo "linux: config lost $want" >&2; exit 1; }
done || missing=1
[ "$missing" = 0 ] || exit 1
echo "linux: compiling $VER (i386)"
make -s ARCH=i386 -j"$(nproc)" bzImage >"$OUT/linux-build.log" 2>&1 || { tail -40 "$OUT/linux-build.log"; exit 1; }
cp arch/x86/boot/bzImage "$OUT/bzImage"
cp .config "$OUT/linux.config"
echo "$KEY" > "$OUT/bzImage.stamp"
echo "linux: $(make -s ARCH=i386 kernelrelease), bzImage $(wc -c < "$OUT/bzImage") bytes"
# keep the source tree for fast local rebuilds unless asked to drop it (CI caches only the outputs)
[ -z "${LINUX_CLEAN:-}" ] || rm -rf "$WORK"
