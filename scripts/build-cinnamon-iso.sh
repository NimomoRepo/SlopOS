#!/bin/bash
# Build SlopOS, Cinnamon edition: an x86_64 live ISO that boots into Cinnamon.
#
#   scripts/build-cinnamon-iso.sh OUT.iso SLOPOS.deb LITE_ISODIR
#
# The base system is Ubuntu 24.04 (noble) from the Ubuntu archive; on top go
# Xorg, LightDM, Cinnamon, the slopos package (slopsh, spm, SlopScript, the
# SlopDE apps, the spm applet, the wallpaper) and the files in edition/overlay.
# LITE_ISODIR is the classic 11 MB SlopOS (build/isodir), which rides along on
# the same ISO as extra boot entries. Needs root (debootstrap, chroot, mounts).
#
# Environment: MIRROR (an Ubuntu archive), SQUASHFS_COMP (xz by default;
# zstd builds a lot faster for local testing).
set -euo pipefail

OUT=$1 DEB=$2 LITE=$3
HERE=$(cd "$(dirname "$0")/.." && pwd)
W=${CIN_WORK:-$HERE/build/cin}
MIRROR=${MIRROR:-http://archive.ubuntu.com/ubuntu}
SUITE=noble
COMP=${SQUASHFS_COMP:-xz}
VERSION=$(sed -n 's/.*SLOPOS_VERSION "v\(.*\)".*/\1/p' "$HERE/src/shell.h")
CODENAME=$(sed -n 's/.*SLOPOS_CODENAME "\(.*\)".*/\1/p' "$HERE/src/shell.h")
ROOT=$W/rootfs
ISO=$W/iso

say() { printf '\033[1;32m==> %s\033[0m\n' "$*"; }
[ "$(id -u)" = 0 ] || { echo "needs root (debootstrap and chroot)"; exit 1; }

# ---- 1. the base system (cached: it only depends on the archive) ----
if [ ! -e "$W/base/.done" ]; then
    say "debootstrap $SUITE from $MIRROR"
    rm -rf "$W/base"; mkdir -p "$W"
    debootstrap --variant=minbase --components=main,universe --include=ca-certificates,gnupg \
        "$SUITE" "$W/base" "$MIRROR"
    touch "$W/base/.done"
fi

say "fresh rootfs from the base"
cleanup() {
    for m in dev/pts dev proc sys run; do umount -l "$ROOT/$m" 2>/dev/null || true; done
}
trap cleanup EXIT
cleanup
rm -rf "$ROOT"; cp -a "$W/base" "$ROOT"; rm -f "$ROOT/.done"
mount --bind /dev "$ROOT/dev"; mount -t devpts devpts "$ROOT/dev/pts"
mount -t proc proc "$ROOT/proc"; mount -t sysfs sysfs "$ROOT/sys"; mount -t tmpfs tmpfs "$ROOT/run"
rm -f "$ROOT/etc/resolv.conf"; cp -L /etc/resolv.conf "$ROOT/etc/resolv.conf"

in_root() { chroot "$ROOT" env DEBIAN_FRONTEND=noninteractive LC_ALL=C.UTF-8 "$@"; }

# packages come from Ubuntu: main + universe, with security updates
rm -f "$ROOT/etc/apt/sources.list"
cat > "$ROOT/etc/apt/sources.list.d/ubuntu.sources" <<EOF
Types: deb
URIs: $MIRROR
Suites: $SUITE $SUITE-updates $SUITE-security
Components: main restricted universe
Signed-By: /usr/share/keyrings/ubuntu-archive-keyring.gpg
EOF
# don't start services inside the chroot
printf '#!/bin/sh\nexit 101\n' > "$ROOT/usr/sbin/policy-rc.d"; chmod +x "$ROOT/usr/sbin/policy-rc.d"
echo slopbox > "$ROOT/etc/hostname"

say "apt: the kernel, live boot, Xorg, LightDM and Cinnamon"
in_root apt-get update -q
# the generic kernel without linux-firmware (half a gigabyte on its own)
KPKG=$(in_root apt-cache depends linux-image-generic | awk '/Depends: linux-image-[0-9]/ {print $2; exit}')
KVER=${KPKG#linux-image-}
APT="apt-get install -y -q --no-install-recommends"
in_root $APT "$KPKG" "linux-modules-extra-$KVER" initramfs-tools zstd casper \
    systemd-sysv systemd-resolved dbus-user-session udev sudo locales tzdata keyboard-configuration \
    metacity console-setup kbd less nano vim-tiny iproute2 iputils-ping curl wget bash-completion \
    network-manager network-manager-gnome wpasupplicant modemmanager- \
    xserver-xorg xserver-xorg-video-all xserver-xorg-input-all x11-xserver-utils x11-utils xauth \
    mesa-utils libgl1-mesa-dri \
    lightdm slick-greeter \
    cinnamon-core cinnamon cinnamon-session cinnamon-settings-daemon cinnamon-control-center \
    cinnamon-screensaver cinnamon-desktop-data nemo gnome-terminal gnome-text-editor \
    gnome-system-monitor file-roller eog evince gnome-calculator xdg-user-dirs-gtk gvfs-backends \
    pipewire-pulse wireplumber pipewire-audio-client-libraries \
    papirus-icon-theme adwaita-icon-theme gnome-themes-extra \
    fonts-inter fonts-dejavu-core fonts-noto-color-emoji \
    python3-gi gir1.2-gtk-3.0 policykit-1 upower xdg-utils libx11-6 xdotool \
    calamares cryptsetup os-prober efibootmgr grub2-common grub-pc-bin grub-efi-amd64-bin \
    grub-efi-amd64-signed shim-signed squashfs-tools rsync dosfstools btrfs-progs xfsprogs fdisk \
    qml-module-qtquick2 qml-module-qtquick-window2 plymouth plymouth-theme-spinner

say "apt: slopos $(basename "$DEB")"
cp "$DEB" "$ROOT/tmp/slopos.deb"
in_root $APT /tmp/slopos.deb
rm "$ROOT/tmp/slopos.deb"

say "SlopOS: branding, defaults, live user"
cp -a "$HERE/edition/overlay/." "$ROOT/"
# we are SlopOS (built on Ubuntu, like Linux Mint); keep Ubuntu's codename for tools that ask
in_root dpkg-divert --quiet --local --no-rename --add /usr/lib/os-release
cat > "$ROOT/usr/lib/os-release" <<EOF
PRETTY_NAME="SlopOS $VERSION $CODENAME"
NAME="SlopOS"
VERSION_ID="$VERSION"
VERSION="$VERSION ($CODENAME)"
VERSION_CODENAME=$SUITE
ID=slopos
ID_LIKE="ubuntu debian"
HOME_URL="https://nimomorepo.github.io/SlopOS/"
SUPPORT_URL="https://github.com/NimomoRepo/SlopOS/issues"
BUG_REPORT_URL="https://github.com/NimomoRepo/SlopOS/issues"
UBUNTU_CODENAME=$SUITE
LOGO=slopos-logo
EOF
ln -sf ../usr/lib/os-release "$ROOT/etc/os-release"
cat > "$ROOT/etc/lsb-release" <<EOF
DISTRIB_ID=SlopOS
DISTRIB_RELEASE=$VERSION
DISTRIB_CODENAME=$SUITE
DISTRIB_DESCRIPTION="SlopOS $VERSION $CODENAME"
EOF
# the Slop logo (drawn by slopde, shipped in the .deb) for the menu button and "About"
install -Dm644 "$ROOT/usr/share/icons/hicolor/256x256/apps/slopos-logo.png" "$ROOT/usr/share/pixmaps/slopos-logo.png"
# applet defaults: the Slop logo on the menu button; SlopOS apps pinned in the window list
python3 - "$ROOT" <<'PY'
import json, sys
root = sys.argv[1]
def patch(applet, values):
    p = f"{root}/usr/share/cinnamon/applets/{applet}/settings-schema.json"
    d = json.load(open(p))
    for k, v in values.items():
        d[k]["default"] = v
    json.dump(d, open(p, "w"), indent=2)
patch("menu@cinnamon.org", {"menu-custom": True, "menu-icon": "/usr/share/pixmaps/slopos-logo.png", "menu-label": "Slop"})
patch("grouped-window-list@cinnamon.org",
      {"pinned-apps": ["nemo.desktop", "slopos-store.desktop", "slopos-terminal.desktop", "org.gnome.Terminal.desktop"]})
PY
# the installer's branding: name, version, logo, wallpaper
B=$ROOT/etc/calamares/branding/slopos
sed -i "s/@VERSION@/$VERSION/g; s/@CODENAME@/$CODENAME/g" "$B/branding.desc"
cp "$ROOT/usr/share/pixmaps/slopos-logo.png" "$B/logo.png"
cp "$ROOT/usr/share/backgrounds/slopos/slop-hills.png" "$B/welcome.png"
# boot splash: Ubuntu's spinner, with the slop drop (or the PC maker's logo) and a SlopOS wordmark
P=$ROOT/usr/share/plymouth/themes/slopos
mkdir -p "$P"
cp "$ROOT"/usr/share/plymouth/themes/spinner/*.png "$P/"
cp "$ROOT/usr/share/icons/hicolor/128x128/apps/slopos-logo.png" "$P/bgrt-fallback.png"
python3 - "$ROOT" "$P/watermark.png" <<'PY' || cp "$ROOT/usr/share/icons/hicolor/48x48/apps/slopos-logo.png" "$P/watermark.png"
import sys, glob
from PIL import Image, ImageDraw, ImageFont
root, out = sys.argv[1:]
font = ImageFont.truetype(glob.glob(root + "/usr/share/fonts/opentype/inter/Inter-SemiBold.otf")[0], 34)
logo = Image.open(root + "/usr/share/icons/hicolor/48x48/apps/slopos-logo.png").convert("RGBA")
w = int(font.getlength("SlopOS"))
im = Image.new("RGBA", (48 + 12 + w, 48), (0, 0, 0, 0))
im.alpha_composite(logo, (0, 0))
ImageDraw.Draw(im).text((60, 24), "SlopOS", font=font, fill=(255, 255, 255, 255), anchor="lm")
im.save(out)
PY
sed -e 's|^ImageDir=.*|ImageDir=/usr/share/plymouth/themes/slopos|' -e 's/^Name=BGRT/Name=SlopOS/' -e '/^Name\[/d' \
    -e 's/^Description=.*/Description=SlopOS: the spinner, the slop drop (or your PC maker'"'"'s logo) and a wordmark/' \
    -e 's/^Font=.*/Font=Inter 12/' -e 's/^TitleFont=.*/TitleFont=Inter Light 30/' \
    "$ROOT/usr/share/plymouth/themes/bgrt/bgrt.plymouth" > "$P/slopos.plymouth"
in_root update-alternatives --install /usr/share/plymouth/themes/default.plymouth default.plymouth \
    /usr/share/plymouth/themes/slopos/slopos.plymouth 200
in_root update-alternatives --set default.plymouth /usr/share/plymouth/themes/slopos/slopos.plymouth

# spm installs into ~/.local/bin: give every new account one, so ~/.profile has it on PATH from the first login
mkdir -p "$ROOT/etc/skel/.local/bin"
in_root glib-compile-schemas /usr/share/glib-2.0/schemas
in_root systemctl enable slopos-selftest.service lightdm.service NetworkManager.service systemd-resolved.service
in_root systemctl set-default graphical.target
sed -i 's/^# *en_US.UTF-8/en_US.UTF-8/' "$ROOT/etc/locale.gen"; in_root locale-gen
echo 'LANG=en_US.UTF-8' > "$ROOT/etc/default/locale"
# NetworkManager manages every interface (Ubuntu's netplan default is for servers)
mkdir -p "$ROOT/etc/NetworkManager/conf.d"; touch "$ROOT/etc/NetworkManager/conf.d/10-globally-managed-devices.conf"

say "initramfs with casper"
in_root update-initramfs -c -k "$KVER" >/dev/null 2>&1 || in_root update-initramfs -u -k "$KVER"

say "clean up"
in_root apt-get clean
rm -rf "$ROOT"/var/lib/apt/lists/* "$ROOT"/tmp/* "$ROOT"/var/tmp/* "$ROOT"/var/log/*.log \
       "$ROOT"/var/cache/debconf/*-old "$ROOT/usr/sbin/policy-rc.d"
: > "$ROOT/etc/machine-id"; rm -f "$ROOT/var/lib/dbus/machine-id"
ln -sf ../run/systemd/resolve/stub-resolv.conf "$ROOT/etc/resolv.conf"
in_root dpkg-query -W --showformat='${Package} ${Version}\n' > "$W/filesystem.manifest"
cleanup

say "squashfs ($COMP)"
rm -rf "$ISO"; mkdir -p "$ISO/casper" "$ISO/boot/grub" "$ISO/.disk" "$ISO/lite"
cp "$ROOT/boot/vmlinuz-$KVER" "$ISO/casper/vmlinuz"
cp "$ROOT/boot/initrd.img-$KVER" "$ISO/casper/initrd"
cp "$W/filesystem.manifest" "$ISO/casper/"
du -sx --block-size=1 "$ROOT" | cut -f1 > "$ISO/casper/filesystem.size"
if [ "$COMP" = xz ]; then CARGS=(-comp xz -Xbcj x86 -b 1M); else CARGS=(-comp "$COMP"); fi
mksquashfs "$ROOT" "$ISO/casper/filesystem.squashfs" "${CARGS[@]}" -noappend \
    -quiet
echo "SlopOS $VERSION \"$CODENAME\" - amd64 ($(date -u +%Y%m%d))" > "$ISO/.disk/info"

say "ISO: GRUB (BIOS + UEFI), with SlopOS Lite along for the ride"
cp "$LITE/boot/vmlinuz" "$LITE/boot/initramfs.gz" "$ISO/lite/"
cp -r "$LITE/boot/classic" "$ISO/lite/classic"
sed "s/@VERSION@/$VERSION/g; s/@CODENAME@/$CODENAME/g" "$HERE/edition/iso/grub.cfg" > "$ISO/boot/grub/grub.cfg"
python3 - "$ROOT/usr/share/backgrounds/slopos/slop-hills.png" "$ISO/boot/grub/background.png" <<'PY' 2>/dev/null || cp "$ROOT/usr/share/backgrounds/slopos/slop-hills.png" "$ISO/boot/grub/background.png"
import sys
from PIL import Image
Image.open(sys.argv[1]).convert("RGB").resize((1024, 768), Image.LANCZOS).save(sys.argv[2], optimize=True)
PY
mkdir -p "$(dirname "$OUT")"
grub-mkrescue -o "$OUT" "$ISO" -- -volid "SLOPOS_${VERSION//./_}" 2>&1 | grep -v "^xorriso : UPDATE" || true
[ -s "$OUT" ]
say "$OUT: $(du -h "$OUT" | cut -f1)"
