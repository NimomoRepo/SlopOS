# SlopOS

**The operating system nobody asked for.** A Linux distribution with its own shell, programming language,
source-based package manager and apps, on the Cinnamon desktop. It's slop, but it's *our* slop.

**New in 1.0 "Cinnamon Roll": SlopOS is fully Cinnamon.** The main edition is now an x86_64 desktop OS: Cinnamon 6
on an Ubuntu 24.04 LTS base (the same base as Linux Mint 22), with the SlopOS theme, the Slop Hills wallpaper, the
spm applet in the panel, every SlopOS app built in, and a Calamares installer. It's a live ISO: boot it, try it,
click *Install SlopOS*. Built by [`scripts/build-cinnamon-iso.sh`](scripts/build-cinnamon-iso.sh), tested on every push.
See [SlopOS 1.0, the Cinnamon edition](#slopos-10-the-cinnamon-edition).

![SlopOS 1.0 on Cinnamon](site/img/cinnamon-edition.webp)

**SlopOS Lite** is the original 11 MB edition, and it's on the same ISO's boot menu (and the website runs it in
your browser).

**Since v0.5, SlopOS Lite is a Linux distribution.** It boots a real Linux 6.17 kernel (built from
source by `scripts/build-linux.sh`), BusyBox init and an initramfs, and then SlopDE 2.0: a desktop drawn
straight onto `/dev/fb0`, with real terminals on ptys (one process per window, `vi` and `top` work), a Task
Manager reading `/proc`, and DHCP networking. The original from-scratch kernel is frozen in `classic/` and still
boots from the GRUB menu as *SlopOS Classic v0.4*.

**Already on Linux Mint?** `sudo apt install ./slopos_1.0.0_amd64.deb` adds just the SlopOS apps to your Cinnamon
desktop. See [the slopos package](#the-slopos-package-on-linux-mint--cinnamon).

**Website, download and in-browser demo: https://nimomorepo.github.io/SlopOS/**

![SlopDE, SlopOS Lite's desktop](site/img/slopde.webp)

```
slop:/home> spm install slopsay
Calculating dependencies... done!

These are the packages that would be slopped, in order:

[slop    N     ] dev-slop/libslop-1.0::slopports
[slop    N     ] dev-slop/libascii-1.0::slopports
[slop    N     ] fun/slopsay-2.2::slopports  USE="color -yell"

Total: 3 packages (3 new), Size of downloads: 0 KiB (all slop is local slop)

>>> Slopping (1 of 3) dev-slop/libslop-1.0::slopports
 * lists.slop FNV64 size ;-) ...                              [ ok ]
 * strings.slop FNV64 size ;-) ...                            [ ok ]
>>> Unpacking source...
>>> Configuring source in /var/tmp/spm/dev-slop/libslop-1.0/work ...
checking for a SlopScript compiler... slopc 0.5 (built in)
checking whether the slop is fresh... yes
>>> Compiling source in /var/tmp/spm/dev-slop/libslop-1.0/work ... (SLOPOPTS="-j1")
  [ 35%] SLOPC    strings.slop (51 lines, 8 funcs)          [####........]
slopc: note: inlined 3 buzzwords for synergy
  [ 60%] SLOPC    lists.slop (55 lines, 8 funcs)            [#######.....]
  [ 70%] LINK     libslop (+ no libraries)                  [########....]
  [ 85%] CHECK    106 lines, 16 functions, 0 oopsies        [##########..]
  [100%] STRIP    0 bytes removed: the slop is load-bearin  [############]
>>> Writing binary package /var/lib/spm/packages/libslop-1.0-4228e3af.slopkg
>>> /lib/libslop.slop
>>> Completed (1 of 3) dev-slop/libslop-1.0::slopports
   ... libascii, then slopsay ...
>>> Recording fun/slopsay in "world" favorites file...
>>> Completed (3 of 3) fun/slopsay-2.2::slopports
spm: 3 package(s) slopped in 1.0s. run it with: slopsay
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

## SlopOS Lite: what's in the box

| Part | What it is | Where |
|---|---|---|
| **Linux 6.17** | Not ours: built from source for i386 from `tinyconfig` plus a config fragment (VESA/simple framebuffer, evdev, ptys, e1000/ne2k, ACPI). `uname -r` says `6.17.0-slop`; the bzImage is under 2 MB | `scripts/build-linux.sh`, `scripts/linux.config-fragment` |
| **BusyBox** | Not ours either: static i386 BusyBox 1.36.1, built from source. `init`, `sh`, `vi`, `awk`, `top`, `udhcpc` and ~390 other commands | `scripts/build-busybox.sh`, `rootfs/etc/inittab`, `rootfs/etc/init.d/` |
| **SlopDE 2.0** | The desktop: window manager, start menu, taskbar, anti-aliased fonts, drawn on `/dev/fb0`, input via evdev. Apps: Terminal (a VT emulator on a pty, scrollback, alternate screen), Linux Shell, Task Manager, My Slop, Slop Store, SlopPad, SlopPaint, Slopsweeper | `src/de.c`, `src/term.c`, `src/tasks.c`, `src/apps.c`, `src/fb.c`, `src/fonts.c` |
| **slopsh** | The login shell: `ls cd cat write append edit rm mkdir date startx`, tab completion, arrow-key history, job control, Ctrl-C, `slopfetch`. Anything else (pipes, redirects, `$(...)`, BusyBox commands) goes to `/bin/sh` | `src/shell.c`, `src/console.c` |
| **SlopScript** | Our language: ints and strings, functions, recursion, loops, a library linker and a copying GC. Scripts start with `#!/usr/bin/slopscript`, so the kernel runs them directly | `src/slopscript.c`, [reference](rootfs/usr/share/doc/slopscript.txt) |
| **spm** | Source-based package manager, Portage-style: categories, versioned dependencies, USE flags, a merge list before every build (`-p`, `-a`), a world set, `spm update` and `spm depclean`, Manifest-verified ports, a binary-package cache, history with merge times. Lots of build output. `spm -f` skips the dramatic pauses | `src/spm.c`, `ports/` |
| **SlopOS Classic** | The v0.4 from-scratch kernel, frozen: Multiboot, paging, ring 3, preemption and ~150 Linux syscalls of its own, with the desktop in the kernel | `classic/src/` |
| **slopsite** | The website, built by CI from this repo, with the ISO booting in-browser via v86 | `site/`, `.github/workflows/` |

slopsh, SlopDE, spm and SlopScript are one static i386 binary (`/usr/bin/slopsh`), picked by `argv[0]`
(`slopde`, `startx`, `spm`, `slopscript`, `slopfetch`), the way BusyBox does it.

## Run SlopOS Lite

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

## SlopOS 1.0, the Cinnamon edition

`slopos-1.0-cinnamon-amd64.iso`, from the [releases](https://github.com/NimomoRepo/SlopOS/releases). It's a hybrid
BIOS/UEFI image (turn Secure Boot off): write it to a USB stick (`dd`, Ventoy, Etcher, Mint's USB Image Writer) or boot it in a VM:

```bash
qemu-system-x86_64 -enable-kvm -m 4096 -smp 2 -cdrom slopos-1.0-cinnamon-amd64.iso
```

- **Live session:** boots straight into Cinnamon as the user `slop` (no password, `sudo` works). Nothing touches
  your disks until you run the installer.
- **Installer:** *Install SlopOS* on the desktop (Calamares): disk, user, password. BIOS or UEFI; ext4, btrfs or
  xfs; optional full-disk encryption. It works offline. Needs 10 GB of disk; 2 GB of RAM (4 GB is nicer).
- **What's SlopOS here:** the Cinnamon theme (`edition/overlay/usr/share/themes/SlopOS`), the defaults
  (`edition/overlay/usr/share/glib-2.0/schemas/90_slopos.gschema.override`: wallpaper, panel with the spm applet,
  favorites, Papirus icons, Inter), the Slop menu button, `/etc/os-release` (`ID=slopos`, `ID_LIKE="ubuntu debian"`),
  the installer's branding, and the `slopos` package: slopsh, spm, SlopScript and every SlopDE app.
- **What's Ubuntu's:** the base system, the kernel (6.8, the generic kernel without `linux-firmware`, so some Wi-Fi
  and AMD GPUs need `sudo apt install linux-firmware`), Cinnamon itself and the apps, all straight from the Ubuntu
  archive. `apt` and Ubuntu's security updates work as usual.
- **Boot menu:** SlopOS 1.0 (Cinnamon), the same in safe graphics mode, and on BIOS machines a *SlopOS Lite*
  submenu with SlopDE on Linux 6.17 i386 and SlopOS Classic.

Build it (needs root for debootstrap and chroot, plus `debootstrap squashfs-tools grub-pc-bin grub-efi-amd64-bin mtools xorriso`):

```bash
make deb iso                      # the slopos package and SlopOS Lite go into it
sudo make cinnamon-iso            # build/slopos-1.0-cinnamon-amd64.iso, ~15 minutes
make test-cinnamon-iso            # BIOS + UEFI boot menus, then the live desktop tests itself
```

`SQUASHFS_COMP=zstd` builds faster (and a bigger ISO); `MIRROR=` picks an Ubuntu mirror. The self-test
(`edition/overlay/usr/lib/slopos/selftest`, run when the kernel command line has `slopos.selftest`) checks from
inside the live system that Cinnamon is up and stays up, the desktop is on screen, the spm applet loaded, the theme
and wallpaper are set, slopfetch, spm and the Slop Store work and the installer is there, and reports on the serial port.

## The slopos package (on Linux Mint / Cinnamon)

Keeping your Mint? Add just the apps. Download `slopos_1.0.0_amd64.deb` from the website or the release, then:

```bash
sudo apt install ./slopos_1.0.0_amd64.deb
```

![SlopOS apps on Linux Mint's Cinnamon](site/img/cinnamon.webp)

- **Menu:** SlopDE Desktop, slopsh Terminal, Slop Store, Task Manager, My Slop, SlopPad, SlopPaint, Slopsweeper.
  Each opens as its own X11 window (Cinnamon's title bar, own panel button and icon); keyboard layouts work.
- **From a terminal:** `slopde --app NAME` with `terminal`, `shell`, `run "CMD"`, `tasks`, `store`, `files`, `pad`,
  `paint`, `mines`, `about`. `slopde` alone runs the whole SlopDE desktop in a resizable window.
- **Applet:** right-click the panel → *Applets* → add **spm - Slop Package Manager**. It lists every port; click one to
  build it (in a terminal window, full build output) or to run it once installed.
- **Wallpaper:** *System Settings → Backgrounds → SlopOS → Slop Hills*.
- **Per-user:** `slopsh`, `spm`, `slopscript` and `slopfetch` are in `/usr/bin`. spm builds into `~/.local/bin` and keeps its
  libraries and database in `~/.local/share/slopos`, so it never needs root. Removing the package leaves those alone.
- The Task Manager shows your own processes; `reboot` in slopsh refuses to reboot your real computer.

It's the same source as the ISO, compiled natively for x86_64 against libX11 (`-DSLOP_HOST -DSLOP_X11`); CI
installs the package with `apt` and loads the applet in a real Cinnamon 6 session on every push.

## Build it

Needs `gcc` with `gcc-multilib`, `make`, `nasm`, `curl`, `bzip2`, `flex`, `bison`, `bc`, `cpio`, `libelf-dev`,
`grub-pc-bin`, `xorriso`, `mtools`, `qemu-system-x86`. The Cinnamon package also needs `libx11-dev` and `dpkg-deb`.

```bash
make iso          # build/slopos.iso (downloads and builds Linux and BusyBox the first time, a few minutes)
make run-iso      # boot it in QEMU
make run-serial   # boot the kernel + initramfs directly, shell on your terminal
make run-classic  # boot SlopOS Classic
make test         # boot the ISO, run the shell/Linux test suite (~150 checks) and the SlopDE GUI test
make deb          # build/slopos_1.0.0_amd64.deb, the SlopOS apps for Linux Mint / Cinnamon
make test-host    # check the .deb: CLI, X11 apps under Xvfb, the applet in Cinnamon (if installed)
sudo make cinnamon-iso  # SlopOS 1.0, the Cinnamon edition (see above)
make site         # build the website into build/site (needs npm + curl for v86)
make serve        # ...and serve it on http://localhost:8000
```

The kernel source comes from Ubuntu's archive copy of the upstream 6.17 tarball and is checked against its
sha256; set `LINUX_TARBALL=/path/to/linux_6.17.0.orig.tar.gz` to use a local copy.

## Packages

### The ports tree: 51 ports in 8 categories

| category | ports |
|---|---|
| `games` | tictactoe, hangman, rps (`+spock`), slopjack (blackjack), slordle (wordle), life (Conway), codebreak (mastermind), snake, guess, fizzbuzz |
| `fun` | slopsay, fortune, slopgen, matrix, bigtext, rainbow, 8ball, excuse, slopomotive (`sl`), slopquarium, slopify |
| `app-text` | caesar, morse, piglatin, slopsum (lorem ipsum), wordfreq, rot13, slopwc |
| `sci` | factor, base, mandelbrot (integer maths only), collatz, primes, calc |
| `app-misc` | cal, bigclock, pomodoro, passgen, roll (`3d6+2`), todo, hello |
| `sys-apps` | slopstat (load, memory and uptime from `/proc`, with bars) |
| `dev-slop` | libslop, libascii, libmath, libcolor, libgrid, libfont |
| `virtual` | sets: `slop-games`, `slop-fun`, `slop-tools` (`type=meta`: no code, just dependencies) |

`spm categories` shows them; `spm list games` lists one category; `spm install slop-games` installs every game.

A port is a directory under `ports/` with a `SLOPBUILD` file and SlopScript sources:

```
name=myapp
version=0.1
type=bin                  # or lib, or meta (a set: only depends=)
description=my very own slop
category=local
depends=libslop           # space-separated; libslop>=1.0 works too
sources=main.slop         # space-separated, concatenated in order
use=+banner               # USE flags (+ = on by default); in the code: if USE_banner then ... end
```

To add a package to the official ports tree, open a pull request with `ports/<name>/` (and run
`tools/manifest.py`, which writes its Manifest; CI checks they're up to date).

### spm 2: Portage, but sloppier (and in places better)

| | |
|---|---|
| `spm install <pkg>` | resolve dependencies, show the merge list, build everything from source. `-p` only shows the list, `-a` asks first, `-1` doesn't add it to your world set. Typo? it asks if you meant the right one |
| `spm update` | bring `@world` up to date: new versions, changed USE flags, changed sources, and every program linked against a library that's being rebuilt (Portage needs `--newuse`, `--changed-deps` and `@preserved-rebuild` for that; spm just does it) |
| `spm depclean` | remove everything nothing in `@world` needs |
| `spm use slopsay +yell` | set a USE flag for one port (writes `package.use` for you); `spm use --global -color` for all; `spm use` lists every flag. `--use=` on the command line is remembered too |
| `spm tree <pkg>` / `spm why <pkg>` | the dependency tree, and what's keeping an installed package around |
| `spm verify` | have the installed files been changed since spm built them? |
| `spm history` | every merge and unmerge with its merge time; the merge list estimates from it |
| `spm sync` | verify every port's Manifest (sizes and FNV-64 checksums); spm also checks a port's Manifest before building it |
| `spm news`, `spm info` | news items (Portage-style), and spm's own setup (`emerge --info`) |
| `spm clean` | empty the slopcache |

**USE flags in a port:** `use=+color yell` (`+` means on by default), `use.yell=description`, and then
`depends=libslop ascii-art?( libascii )` and `sources=main.slop yell?( yell.slop )`. In the program, each flag is a
variable: `if USE_yell then ... end`. Settings live in `/etc/spm/make.slop` and `/etc/spm/package.use`
(`~/.config/spm/` on Mint/Cinnamon).

**slopcache:** every build is kept as a binary package keyed by its exact sources, USE flags and linked libraries.
Flip a flag back, remove and reinstall, or reinstall a library: spm reuses the binary instead of compiling again.

The rest: `spm list`, `spm search <word>`, `spm info <pkg>`, `spm remove <pkg>`, `spm installed`, `spm world`,
`spm new <name>`, `spm build <dir>`, `spm manifest <dir>`.

## Layout

```
src/        the SlopOS userland: slopsh, SlopDE (+ terminal emulator, Task Manager, apps), SlopScript, spm
classic/    SlopOS Classic: the frozen v0.4 from-scratch kernel and its boot files
fonts/      Inter and Spleen sources (baked into src/fonts.c by tools/genfonts.py)
scripts/    Linux and BusyBox builds (+ the kernel config fragment), build-deb.sh, build-cinnamon-iso.sh
cinnamon/   the spm panel applet and the wallpaper list for Cinnamon
edition/    the Cinnamon edition: files laid over the Ubuntu base (theme, defaults, installer, self-test), GRUB menu
tools/      font baker, pam2png (icons and wallpaper for the .deb)
ports/      the ports tree (in the initramfs at /usr/ports)
rootfs/     other files in the initramfs (/etc, init scripts, /home, docs)
tests/      QEMU-driven integration tests (serial + mouse-driven GUI), host_test.py for the .deb,
            cinnamon_iso_test.py for the Cinnamon edition
site/       the website
```

## Roadmap

- [x] A desktop (SlopDE)
- [x] Arrow keys, tab completion, history
- [x] Run real Linux binaries (static i386)
- [x] Become a Linux distribution
- [x] Real terminals on ptys, a Task Manager
- [x] Cinnamon compatible (the apps, on Linux Mint)
- [x] Fully Cinnamon: SlopOS 1.0, an x86_64 desktop OS with an installer
- [x] A persistent filesystem on disk (install the Cinnamon edition)
- [ ] Dynamically linked programs (a libc on the ISO)
- [ ] Arrays in SlopScript
- [x] UEFI boot, x86_64 (the Cinnamon edition)
- [ ] Secure Boot for the live ISO

## License

GPL-3.0, see [LICENSE](LICENSE). The ISO includes [Linux](https://kernel.org/) 6.17 and [BusyBox](https://busybox.net/) 1.36.1
(both GPL-2.0), built unmodified from upstream source by `scripts/build-linux.sh` and `scripts/build-busybox.sh`;
the kernel configuration used is in `scripts/linux.config-fragment`. The in-browser demo uses [v86](https://github.com/copy/v86) (BSD-2-Clause)
and SeaBIOS/VGABIOS (LGPL), downloaded at site build time. Fonts: [Inter](https://rsms.me/inter/) (SIL OFL 1.1,
`fonts/LICENSE-inter.txt`) and [Spleen](https://github.com/fcambus/spleen) (BSD-2-Clause, `fonts/LICENSE-spleen`).
