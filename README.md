# SlopOS

**The operating system nobody asked for.** A from-scratch x86 OS with its own kernel, shell,
filesystem, programming language and source-based package manager. It's slop, but it's *our* slop.

**Website, download and in-browser demo: https://nimomorepo.github.io/SlopOS/**

```
slop:/home> spm install slopsay
==> Building libslop 1.0 (lib)
==> Building libascii 1.0 (lib)
==> Building slopsay 2.1 (bin)
spm: 3 package(s) built and installed. run it with: slopsay
slop:/home> slopsay zero mistakes
 ________________
< zero mistakes >
 ----------------
```

## Everything is ours

| Part | What it is | Where |
|---|---|---|
| **slopkernel** | 32-bit Multiboot kernel: VGA text console mirrored to COM1, PS/2 keyboard, TSC clock calibrated against the PIT, first-fit heap | `src/kernel.c`, `src/console.c`, `src/timer.c`, `src/lib.c` |
| **SlopFS** | In-RAM filesystem, unpacked from a tar initrd at boot | `src/fs.c`, `rootfs/` |
| **slopsh** | The shell: `ls cd cat write append edit rm mkdir`, history, Ctrl-C, a line editor, `slopfetch` | `src/shell.c` |
| **SlopScript** | Our language: ints and strings, functions, recursion, loops, a library linker and a copying GC | `src/slopscript.c`, [reference](rootfs/usr/share/doc/slopscript.txt) |
| **spm** | Source-based package manager: dependency resolution, compile, link, check, install, remove | `src/spm.c`, `ports/` |
| **slopsite** | The website, built by CI from this repo, with the ISO booting in-browser via v86 | `site/`, `.github/workflows/` |

## Run it

```bash
qemu-system-i386 -m 128 -cdrom slopos.iso
```

Add `-nographic` to use the shell over the serial port in your terminal (quit with `Ctrl-A X`).
VirtualBox/VMware work too (type *Other 32-bit*, no disk). For real hardware, `dd` the ISO to a USB stick
and boot in legacy BIOS/CSM mode.

## Build it

Needs `gcc` (with `-m32`), `nasm`, `make`, `grub-pc-bin`, `xorriso`, `mtools`, `qemu-system-x86`.

```bash
make iso          # build/slopos.iso
make run-iso      # boot it in QEMU
make run-serial   # boot the kernel directly, shell on your terminal
make test         # boot the ISO and run the full test suite (~100 checks)
make site         # build the website into build/site (needs npm + curl for v86)
make serve        # ...and serve it on http://localhost:8000
```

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
src/        kernel, console, timer, heap, SlopFS, SlopScript, spm, shell
ports/      the ports tree (built into the initrd at /usr/ports)
rootfs/     other files in the initrd (/etc, /home, docs)
tests/      QEMU-driven integration tests
site/       the website
```

## Roadmap

- [ ] Interrupts (IDT) and an interrupt-driven keyboard with arrow keys
- [ ] Paging and user mode
- [ ] A persistent filesystem on disk
- [ ] Arrays in SlopScript
- [ ] UEFI boot

## License

GPL-3.0, see [LICENSE](LICENSE). The in-browser demo uses [v86](https://github.com/copy/v86) (BSD-2-Clause)
and SeaBIOS/VGABIOS (LGPL), downloaded at site build time.
