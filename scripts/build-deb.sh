#!/bin/sh
# Package the hosted SlopOS userland as a .deb for Linux Mint / Cinnamon (and
# any other amd64 Debian/Ubuntu desktop).
# usage: build-deb.sh <slopsh-binary> <version> <out.deb>
set -eu
BIN=$1 VERSION=$2 OUT=$3
HERE=$(cd "$(dirname "$0")/.." && pwd)
WORK=$(dirname "$OUT")/deb-root
rm -rf "$WORK"
mkdir -p "$WORK/DEBIAN" "$WORK/usr/bin" "$WORK/usr/share/slopos/doc" "$WORK/usr/share/applications" \
         "$WORK/usr/share/backgrounds/slopos" "$WORK/usr/share/gnome-background-properties" \
         "$WORK/usr/share/cinnamon-background-properties" "$WORK/usr/share/cinnamon/applets" \
         "$WORK/usr/share/doc/slopos"

install -m 755 "$BIN" "$WORK/usr/bin/slopsh"
for n in slopde spm slopscript slopfetch; do ln -s slopsh "$WORK/usr/bin/$n"; done
cp -r "$HERE/ports" "$WORK/usr/share/slopos/ports"
cp "$HERE/rootfs/usr/share/doc/slopscript.txt" "$WORK/usr/share/slopos/doc/"

# icons and the wallpaper, drawn by SlopDE itself
T=$(mktemp -d)
for app in desktop terminal shell tasks store files pad paint mines about logo; do
    for size in 48 128 256; do
        d="$WORK/usr/share/icons/hicolor/${size}x${size}/apps"
        mkdir -p "$d"
        "$WORK/usr/bin/slopde" --render-icon "$app" "$size" "$T/i.pam"
        python3 "$HERE/tools/pam2png.py" "$T/i.pam" "$d/slopos-$app.png"
    done
done
"$WORK/usr/bin/slopde" --render-wallpaper 1920 1080 "$T/w.pam"
python3 "$HERE/tools/pam2png.py" "$T/w.pam" "$WORK/usr/share/backgrounds/slopos/slop-hills.png"
rm -rf "$T"
cp "$HERE/cinnamon/slopos-backgrounds.xml" "$WORK/usr/share/gnome-background-properties/slopos.xml"
cp "$HERE/cinnamon/slopos-backgrounds.xml" "$WORK/usr/share/cinnamon-background-properties/slopos.xml"

# the spm panel applet
cp -r "$HERE/cinnamon/spm@slopos" "$WORK/usr/share/cinnamon/applets/"
cp "$WORK/usr/share/icons/hicolor/48x48/apps/slopos-store.png" "$WORK/usr/share/cinnamon/applets/spm@slopos/icon.png"

# menu entries: id, name, generic name, comment, command, icon, categories, keywords, window class
desktop() {
    f="$WORK/usr/share/applications/slopos-$1.desktop"
    {
        echo "[Desktop Entry]"
        echo "Type=Application"
        echo "Name=$2"
        echo "GenericName=$3"
        echo "Comment=$4"
        echo "Exec=$5"
        echo "Icon=slopos-$6"
        echo "Categories=$7"
        echo "Keywords=slop;slopos;$8"
        echo "StartupWMClass=$9"
        echo "StartupNotify=false"
    } > "$f"
}
desktop desktop  "SlopDE"            "Desktop"          "The whole SlopOS desktop, in a window"            "slopde"                  desktop  "System;"                  "desktop;de;"          SlopDE
desktop terminal "slopsh"            "Terminal"         "SlopOS's shell, in a SlopDE terminal"             "slopde --app terminal"   terminal "System;TerminalEmulator;" "shell;terminal;"      slop-terminal
desktop store    "Slop Store"        "Package Manager"  "Build and install SlopOS packages from source"    "slopde --app store"      store    "System;Settings;PackageManager;" "spm;packages;store;"  slop-store
desktop tasks    "Slop Task Manager" "System Monitor"   "Processes, CPU and memory, the slop way"          "slopde --app tasks"      tasks    "System;Monitor;"          "processes;cpu;"       slop-tasks
desktop files    "My Slop"           "File Manager"     "Browse your files, run .slop programs"            "slopde --app files"      files    "System;FileTools;FileManager;" "files;"               slop-files
desktop pad      "SlopPad"           "Text Editor"      "A code editor that knows SlopScript"              "slopde --app pad %f"     pad      "Utility;TextEditor;"      "editor;slopscript;"   slop-pad
desktop paint    "SlopPaint"         "Paint"            "16 colours, 3 brushes, infinite slop"             "slopde --app paint"      paint    "Graphics;"                "paint;draw;"          slop-paint
desktop mines    "Slopsweeper"       "Minesweeper"      "A classic, slopped"                               "slopde --app mines"      mines    "Game;LogicGame;"          "game;mines;"          slop-mines

cat > "$WORK/usr/share/doc/slopos/copyright" <<EOF
Format: https://www.debian.org/doc/packaging-manuals/copyright-format/1.0/
Upstream-Name: SlopOS
Source: https://github.com/NimomoRepo/SlopOS

Files: *
License: GPL-3.0-or-later
 On Debian systems, the full text is in /usr/share/common-licenses/GPL-3.

Files: fonts baked into /usr/bin/slopsh
Comment: Inter (SIL OFL 1.1) and Spleen (BSD-2-Clause), see the source repository.
EOF

SIZE=$(du -sk "$WORK/usr" | cut -f1)
cat > "$WORK/DEBIAN/control" <<EOF
Package: slopos
Version: $VERSION
Architecture: amd64
Maintainer: SlopOS Project <slopos@users.noreply.github.com>
Installed-Size: $SIZE
Depends: libc6 (>= 2.34), libx11-6
Suggests: cinnamon
Section: misc
Priority: optional
Homepage: https://nimomorepo.github.io/SlopOS/
Description: SlopOS's shell, desktop apps and package manager, for Cinnamon
 The SlopOS userland, visiting your distribution: slopsh, the SlopScript
 language, the spm source-based package manager, and the SlopDE apps
 (Slop Store, Task Manager, My Slop, SlopPad, SlopPaint, Slopsweeper and a
 terminal), each in its own window with Cinnamon menu entries and icons.
 Also: an spm applet for the Cinnamon panel, the Slop Hills wallpaper, and
 the whole SlopDE desktop in a window (slopde). spm installs per user, into
 ~/.local/bin, so it never needs root.
EOF
find "$WORK" -exec touch -h -d @1 {} +
dpkg-deb --root-owner-group -Zxz --build "$WORK" "$OUT" >/dev/null
echo "deb: $OUT ($(du -k "$OUT" | cut -f1) KiB)"
