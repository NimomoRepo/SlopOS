# SlopOS

**The operating system nobody asked for.** A tiny Linux distribution with its own desktop, shell,
programming language and source-based package manager. It's slop, but it's *our* slop.

**New in v0.5 "Slop Hills": SlopOS is a Linux distribution.** It boots a real Linux 6.17 kernel (built from
source by `scripts/build-linux.sh`), BusyBox init and an initramfs, and then SlopDE 2.0: a desktop drawn
straight onto `/dev/fb0`, with real terminals on ptys (one process per window, `vi` and `top` work), a Task
Manager reading `/proc`, and DHCP networking. The original from-scratch kernel is frozen in `classic/` and still
boots from the GRUB menu as *SlopOS Classic v0.4*.

**Website, download and in-browser demo: https://nimomorepo.github.io/SlopOS/**

![SlopDE](site/img/slopde.webp)

```
slop:/home> spm install slopsay
==> Building libslop 1.0 (lib)
  -> source: /usr/ports/libslop
checking for a SlopScript compiler... slopc 0.4 (built in)
checking whether the slop is fresh... yes
  [ 35%] SLOPC    strings.slop -> strings.slop.o        [####........]
  [ 60%] SLOPC    lists.slop -> lists.slop.o            [#######.....]
slopc: warning: function looks suspiciously like it works [-Wsuspicious-success]
  [ 70%] LINK     libslop (+ no libraries)              [########....]
  [ 85%] CHECK    106 lines, 16 functions, 0 oopsies    [##########..]
  [ 95%] OPTIMIZE -O3 -fslop -funroll-vibes             [###########.]
  [100%] STRIP    0 bytes removed: the slop is load-bea [############]
  -> installed /lib/libslop.slop
==> Building libascii 1.0 (lib)
==> Building slopsay 2.1 (bin)
spm: 3 package(s) built and installed. run it with: slopsay
slop:/home> slopsay zero mistakes
 ________________
< zero mistakes >
 ----------------
```

```
slop:/home> uname -a
Linux slopbox 6.17.0-slop #1 Mon Dec 14 19:26:49 UTC 2026 i686 GNU/Linux
slop:/home> seq 1 100 | awk '{s+=$1} END {print s}'
5050
slop:/home> ip -4 addr show eth0 | grep inet
    inet 10.0.2.15/24 scope global eth0
slop:/home> sh
root@slopbox:/home# tar czf /tmp/ex.tgz examples && tar tzf /tmp/ex.tgz | wc -l
4
```

## What's in the box

| Part | What it is | Where |
|---|---|---|
| **Linux 6.17** | Not ours: built from source for i386 from `tinyconfig` plus a config fragment (VESA/simple framebuffer, evdev, ptys, e1000/ne2k, ACPI). `uname -r` says `6.17.0-slop`; the bzImage is under 2 MB | `scripts/build-linux.sh`, `scripts/linux.config-fragment` |
| **BusyBox** | Not ours either: static i386 BusyBox 1.36.1, built from source. `init`, `sh`, `vi`, `awk`, `top`, `udhcpc` and ~390 other commands | `scripts/build-busybox.sh`, `rootfs/etc/inittab`, `rootfs/etc/init.d/` |
| **SlopDE 2.0** | The desktop: window manager, start menu, taskbar, anti-aliased fonts, drawn on `/dev/fb0`, input via evdev. Apps: Terminal (a VT emulator on a pty, scrollback, alternate screen), Linux Shell, Task Manager, My Slop, Slop Store, SlopPad, SlopPaint, Slopsweeper | `src/de.c`, `src/term.c`, `src/tasks.c`, `src/apps.c`, `src/fb.c`, `src/fonts.c` |
| **slopsh** | The login shell: `ls cd cat write append edit rm mkdir date startx`, tab completion, arrow-key history, job control, Ctrl-C, `slopfetch`. Anything else (pipes, redirects, `$(...)`, BusyBox commands) goes to `/bin/sh` | `src/shell.c`, `src/console.c` |
| **SlopScript** | Our language: ints and strings, functions, recursion, loops, a library linker and a copying GC. Scripts start with `#!/usr/bin/slopscript`, so the kernel runs them directly | `src/slopscript.c`, [reference](rootfs/usr/share/doc/slopscript.txt) |
| **spm** | Source-based package manager: dependency resolution, configure, compile, link, check, optimize, strip, install into `/usr/local/bin`, remove. Lots of build output. `spm -f` skips the dramatic pauses | `src/spm.c`, `ports/` |
| **SlopOS Classic** | The v0.4 from-scratch kernel, frozen: Multiboot, paging, ring 3, preemption and ~150 Linux syscalls of its own, with the desktop in the kernel | `classic/src/` |
| **slopsite** | The website, built by CI from this repo, with the ISO booting in-browser via v86 | `site/`, `.github/workflows/` |

slopsh, SlopDE, spm and SlopScript are one static i386 binary (`/usr/bin/slopsh`), picked by `argv[0]`
(`slopde`, `startx`, `spm`, `slopscript`, `slopfetch`), the way BusyBox does it.

## Run it

```bash
qemu-system-i386 -m 256 -cdrom slopos.iso
```

It boots into SlopDE. The boot menu also has *console only* and *SlopOS Classic* entries.
Add `-nographic` to get slopsh on the serial port in your terminal (quit with `Ctrl-A X`); add
`-nic user,model=e1000` (QEMU's default) and it gets an address by DHCP. VirtualBox/VMware work too
(type *Other Linux 32-bit*, 256 MB, no disk). For real hardware, `dd` the ISO to a USB stick and boot in legacy
BIOS/CSM mode; the kernel only has drivers for common VM hardware.

In SlopDE: <kbd>Ctrl+Alt+T</kbd> opens a terminal, <kbd>Alt+Tab</kbd> switches windows, <kbd>Alt+F4</kbd> closes
one, the Windows key opens the start menu, <kbd>Ctrl+Alt+Del</kbd> logs off back to slopsh (`startx` to return).

## Build it

Needs `gcc` with `gcc-multilib`, `make`, `nasm`, `curl`, `bzip2`, `flex`, `bison`, `bc`, `cpio`, `libelf-dev`,
`grub-pc-bin`, `xorriso`, `mtools`, `qemu-system-x86`.

```bash
make iso          # build/slopos.iso (downloads and builds Linux and BusyBox the first time, a few minutes)
make run-iso      # boot it in QEMU
make run-serial   # boot the kernel + initramfs directly, shell on your terminal
make run-classic  # boot SlopOS Classic
make test         # boot the ISO, run the shell/Linux test suite (~150 checks) and the SlopDE GUI test
make site         # build the website into build/site (needs npm + curl for v86)
make serve        # ...and serve it on http://localhost:8000
```

The kernel source comes from Ubuntu's archive copy of the upstream 6.17 tarball and is checked against its
sha256; set `LINUX_TARBALL=/path/to/linux_6.17.0.orig.tar.gz` to use a local copy.

## Packages

A port is a directory under `ports/` with a `SLOPBUILD` file and SlopScript sources:

```
name=myapp
version=0.1
type=bin                  # or lib
description=my very own slop
depends=libslop           # space-separated
sources=main.slop         # space-separated, concatenated in order
```

Inside SlopOS: `spm list`, `spm info <pkg>`, `spm install <pkg>`, `spm remove <pkg>`, `spm new <name>`,
`spm build <dir>`. To add a package to the official ports tree, open a pull request with `ports/<name>/`.

## Layout

```
src/        the SlopOS userland: slopsh, SlopDE (+ terminal emulator, Task Manager, apps), SlopScript, spm
classic/    SlopOS Classic: the frozen v0.4 from-scratch kernel and its boot files
fonts/      Inter and Spleen sources (baked into src/fonts.c by tools/genfonts.py)
scripts/    Linux and BusyBox builds (+ the kernel config fragment)
ports/      the ports tree (in the initramfs at /usr/ports)
rootfs/     other files in the initramfs (/etc, init scripts, /home, docs)
tests/      QEMU-driven integration tests (serial + mouse-driven GUI)
site/       the website
```

## Roadmap

- [x] A desktop (SlopDE)
- [x] Arrow keys, tab completion, history
- [x] Run real Linux binaries (static i386)
- [x] Become a Linux distribution
- [x] Real terminals on ptys, a Task Manager
- [ ] A persistent filesystem on disk
- [ ] Dynamically linked programs (a libc on the ISO)
- [ ] Arrays in SlopScript
- [ ] UEFI boot, x86_64

## License

GPL-3.0, see [LICENSE](LICENSE). The ISO includes [Linux](https://kernel.org/) 6.17 and [BusyBox](https://busybox.net/) 1.36.1
(both GPL-2.0), built unmodified from upstream source by `scripts/build-linux.sh` and `scripts/build-busybox.sh`;
the kernel configuration used is in `scripts/linux.config-fragment`. The in-browser demo uses [v86](https://github.com/copy/v86) (BSD-2-Clause)
and SeaBIOS/VGABIOS (LGPL), downloaded at site build time. Fonts: [Inter](https://rsms.me/inter/) (SIL OFL 1.1,
`fonts/LICENSE-inter.txt`) and [Spleen](https://github.com/fcambus/spleen) (BSD-2-Clause, `fonts/LICENSE-spleen`).
