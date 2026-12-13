/* SlopOS kernel entry. */
#include "lib.h"
#include "io.h"
#include "console.h"
#include "timer.h"
#include "fs.h"
#include "shell.h"

struct mb_info {
    uint32_t flags, mem_lower, mem_upper, boot_device, cmdline, mods_count, mods_addr;
};
struct mb_mod { uint32_t start, end, string, reserved; };

extern char _kernel_end[];

static void ok(const char *what) {
    uint8_t c = console_get_color();
    kputs("[ "); console_set_color(0x0A); kputs("SLOP"); console_set_color(c); kprintf(" ] %s\n", what);
}

void kmain(uint32_t magic, const struct mb_info *mbi) {
    console_init();
    shell_banner();
    kputc('\n');

    uintptr_t heap_start = (uintptr_t)_kernel_end;
    uintptr_t heap_end = 32u << 20;
    const uint8_t *initrd = 0;
    size_t initrd_len = 0;
    if (magic != 0x2BADB002) kputs("warning: not booted by a Multiboot loader; guessing 32 MiB of RAM\n");
    else {
        if (mbi->flags & 1) heap_end = 0x100000u + mbi->mem_upper * 1024u;
        if ((mbi->flags & 8) && mbi->mods_count) {
            const struct mb_mod *m = (const struct mb_mod *)mbi->mods_addr;
            initrd = (const uint8_t *)m[0].start;
            initrd_len = m[0].end - m[0].start;
            for (uint32_t i = 0; i < mbi->mods_count; i++)
                if (m[i].end > heap_start) heap_start = m[i].end;
        }
    }
    if (heap_end > (1u << 30)) heap_end = 1u << 30;
    heap_init(heap_start, heap_end);
    char msg[80];
    ksnprintf(msg, sizeof msg, "heap: %u MiB of premium RAM", (uint32_t)((heap_end - heap_start) >> 20));
    ok(msg);

    timer_init();
    rng_seed((uint32_t)rdtsc() | 1);
    ok("timer: calibrated the TSC against the PIT");

    fs_init();
    if (initrd) {
        int n = fs_load_tar(initrd, initrd_len);
        ksnprintf(msg, sizeof msg, "slopfs: unpacked %d files from the initrd", n);
        ok(msg);
    } else kputs("[ MEH  ] no initrd: the ports tree is empty\n");
    fs_mkdir_p("/bin"); fs_mkdir_p("/lib"); fs_mkdir_p("/var/spm"); fs_mkdir_p("/home");
    kstrlcpy(fs_cwd, "/home", FS_PATH);
    ok("slopsh: ready to slop");

    fs_node *motd = fs_lookup("/etc/motd");
    kputc('\n');
    if (motd) kputs(motd->data);
    else kputs("Type 'help' for commands.\n");
    kputc('\n');
    shell_run();
}
