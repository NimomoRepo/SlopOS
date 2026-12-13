# SlopOS

A tiny hobby x86 operating system. It boots, it has a shell, it generates slop.

```
slop> slop 2
> Introducing: artisanal monolith that nobody asked for.
> Introducing: serverless paradigm at scale.
```

## What's in it

- Multiboot 1 kernel (32-bit, protected mode, loaded by GRUB or QEMU's `-kernel`)
- VGA text console, mirrored to the COM1 serial port
- Polled PS/2 keyboard and serial input
- `slopsh`, a tiny shell: `help`, `clear`, `echo`, `slop`, `color`, `mem`, `uptime`, `about`, `reboot`, `halt`

No interrupts, no paging and no filesystem yet. Those come next.

## Build and run

You need `gcc` (with `-m32` support), `nasm`, GNU `ld`, `make` and `qemu-system-i386`.

```bash
make            # builds build/slopos.elf
make run        # QEMU window with VGA + keyboard
make run-serial # headless, shell on your terminal (Ctrl-A X to quit)
```

## Layout

| File             | Purpose                                     |
|------------------|---------------------------------------------|
| `src/boot.asm`   | Multiboot header, stack, jump to `kmain`    |
| `src/kernel.c`   | Console, input drivers and the shell        |
| `src/linker.ld`  | Loads the kernel at 1 MiB                   |

## Roadmap

- [ ] GDT/IDT and interrupt-driven keyboard
- [ ] PIT timer and a real `uptime`
- [ ] Physical memory allocator and paging
- [ ] A RAM filesystem
- [ ] User mode

## License

GPL-3.0, see [LICENSE](LICENSE).
