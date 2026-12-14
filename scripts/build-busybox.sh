#!/bin/sh
# Build a static i386 BusyBox from source for SlopOS's Linux compatibility layer.
# usage: build-busybox.sh <out-dir>     (produces <out-dir>/busybox)
# Needs gcc-multilib (32-bit glibc). The source tarball is checked against its sha256.
set -eu
VER=1.36.1
SHA=b8cc24c9574d809e7279c3be349795c5d5ceb6fdf19ca709f80cde50e47de314
URL=https://archive.ubuntu.com/ubuntu/pool/main/b/busybox/busybox_$VER.orig.tar.bz2
OUT=$(mkdir -p "$1" && cd "$1" && pwd)
HERE=$(cd "$(dirname "$0")/.." && pwd)
KEY=$(cat "$HERE/scripts/busybox.config-fragment" "$0" | sha256sum | cut -c1-16)
[ -x "$OUT/busybox" ] && [ "$(cat "$OUT/busybox.stamp" 2>/dev/null)" = "$KEY" ] && { echo "busybox: up to date"; exit 0; }

WORK="$OUT/src"
mkdir -p "$WORK"
if [ ! -f "$WORK/busybox-$VER.tar.bz2" ]; then
    echo "busybox: downloading $VER"
    curl -sfL -o "$WORK/busybox-$VER.tar.bz2.part" "$URL"
    mv "$WORK/busybox-$VER.tar.bz2.part" "$WORK/busybox-$VER.tar.bz2"
fi
echo "$SHA  $WORK/busybox-$VER.tar.bz2" | sha256sum -c - >/dev/null
rm -rf "$WORK/busybox-$VER"
tar xjf "$WORK/busybox-$VER.tar.bz2" -C "$WORK"
cd "$WORK/busybox-$VER"
make -s defconfig >/dev/null
# apply our fragment: each line is CONFIG_X=value or "# CONFIG_X is not set"
while IFS= read -r line; do
    case "$line" in
        "# CONFIG_"*" is not set") key=${line#\# }; key=${key%% *} ;;
        CONFIG_*=*) key=${line%%=*} ;;
        *) continue ;;
    esac
    sed -i "/^$key=/d; /^# $key is not set/d" .config
    echo "$line" >> .config
done < "$HERE/scripts/busybox.config-fragment"
yes "" | make -s oldconfig >/dev/null
echo "busybox: compiling (static, i386)"
make -s -j"$(nproc)" >/dev/null 2>"$OUT/busybox-build.log" || { tail -30 "$OUT/busybox-build.log"; exit 1; }
cp busybox "$OUT/busybox"
strip "$OUT/busybox"
echo "$KEY" > "$OUT/busybox.stamp"
echo "busybox: $(wc -c < "$OUT/busybox") bytes, $(./busybox --list | wc -l) applets"
