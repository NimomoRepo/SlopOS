/* SlopOS kernel entry. */
#include "lib.h"
#include "io.h"
#include "console.h"
#include "timer.h"
#include "fs.h"
#include "fb.h"
#include "de.h"
#include "cpu.h"
#include "linux.h"
#include "shell.h"

struct mb_info {
    uint32_t flags, mem_lower, mem_upper, boot_device, cmdline, mods_count, mods_addr;
    uint32_t syms[4], mmap_length, mmap_addr, drives_length, drives_addr, config_table;
    uint32_t boot_loader_name, apm_table, vbe_control_info, vbe_mode_info;
    uint16_t vbe_mode, vbe_interface_seg, vbe_interface_off, vbe_interface_len;
    uint32_t fb_addr_lo, fb_addr_hi, fb_pitch, fb_width, fb_height;
    uint8_t fb_bpp, fb_type;
    uint16_t fb_pad;   /* GRUB's colour-info union is 4-byte aligned: it starts at 112 */
    uint8_t r_pos, r_size, g_pos, g_size, b_pos, b_size;
} __attribute__((packed));
struct mb_mod { uint32_t start, end, string, reserved; };

extern char _kernel_end[];

static void ok(const char *what) {
    uint8_t c = console_get_color();
    console_set_color(0x07); kputs("[ ");
    console_set_color(0x0A); kputs("SLOP");
    console_set_color(0x07); kputs(" ] ");
    console_set_color(c); kprintf("%s\n", what);
}

/* a short graphical splash, because we can */
static void splash(void) {
    gctx g = g_screen();
    int cx = fb_w / 2, cy = fb_h / 2 - 40;
    for (int f = 0; f <= 40; f++) {
        g_vgrad(&g, 0, 0, fb_w, fb_h, 0x0b1f4a, 0x05091a);
        g_text_center(&g, &font_ui_huge, 0, cy - 40, fb_w, "SlopOS", 0xffffff);
        g_text_center(&g, &font_ui, 0, cy + 22, fb_w, "maximum slop. zero mistakes.", 0x8fb3ff);
        int bw = 220, bx = cx - bw / 2, by = cy + 62;
        g_rrect(&g, bx, by, bw, 8, 4, 0x1b2a52);
        g_rrect_grad(&g, bx, by, 8 + (bw - 8) * f / 40, 8, 4, 0x48c75a, 0x2f7ff5, 0);
        fb_present();
        timer_sleep(25);
    }
}

void kmain(uint32_t magic, const struct mb_info *mbi) {
    console_init();
    uintptr_t heap_start = (uintptr_t)_kernel_end;
    uintptr_t heap_end = 32u << 20;
    const uint8_t *initrd = 0;
    size_t initrd_len = 0;
    char cmdline[128] = "";
    int have_fb = 0;
    uint32_t fbaddr = 0, fbpitch = 0, fbw = 0, fbh = 0, fbbpp = 0;
    int rp = 16, gp = 8, bp = 0;
    if (magic == 0x2BADB002) {
        if (mbi->flags & 1) heap_end = 0x100000u + mbi->mem_upper * 1024u;
        if ((mbi->flags & 4) && mbi->cmdline) kstrlcpy(cmdline, (const char *)mbi->cmdline, sizeof cmdline);
        if ((mbi->flags & 8) && mbi->mods_count) {
            const struct mb_mod *m = (const struct mb_mod *)mbi->mods_addr;
            initrd = (const uint8_t *)m[0].start;
            initrd_len = m[0].end - m[0].start;
            for (uint32_t i = 0; i < mbi->mods_count; i++)
                if (m[i].end > heap_start) heap_start = m[i].end;
        }
        if ((mbi->flags & (1u << 12)) && mbi->fb_type == 1 && !mbi->fb_addr_hi) {
            have_fb = 1;
            fbaddr = mbi->fb_addr_lo; fbpitch = mbi->fb_pitch; fbw = mbi->fb_width; fbh = mbi->fb_height; fbbpp = mbi->fb_bpp;
            rp = mbi->r_pos; gp = mbi->g_pos; bp = mbi->b_pos;
        }
    }
    if (heap_end > USER_LO) heap_end = USER_LO;      /* above that is where Linux programs live */
    heap_init(heap_start, heap_end);
    timer_init();
    rng_seed((uint32_t)rdtsc() | 1);

    if (have_fb && !fb_init(fbaddr, fbpitch, fbw, fbh, fbbpp, rp, gp, bp)) {
        if (!strstr(cmdline, "nosplash")) splash();
        console_set_mode(CON_FB, fb_w / 8, fb_h / 16);
    }
    shell_banner();
    kputc('\n');
    if (magic != 0x2BADB002) kputs("warning: not booted by a Multiboot loader; guessing 32 MiB of RAM\n");
    char msg[96];
    ksnprintf(msg, sizeof msg, "heap: %u MiB of premium RAM", (uint32_t)((heap_end - heap_start) >> 20));
    ok(msg);
    ok("timer: calibrated the TSC against the PIT");
    if (fb_ok) { ksnprintf(msg, sizeof msg, "display: %dx%d framebuffer, %u bpp (rgb at %d/%d/%d)", fb_w, fb_h, fbbpp, rp, gp, bp); ok(msg); }
    else ok("display: VGA text mode, 80x25, retro slop");
    mouse_init();
    ok("input: PS/2 keyboard + mouse, COM1 serial");

    fs_init();
    if (initrd) {
        int n = fs_load_tar(initrd, initrd_len);
        ksnprintf(msg, sizeof msg, "slopfs: unpacked %d files from the initrd", n);
        ok(msg);
    } else kputs("[ MEH  ] no initrd: the ports tree is empty\n");
    fs_mkdir_p("/bin"); fs_mkdir_p("/lib"); fs_mkdir_p("/var/spm"); fs_mkdir_p("/home");
    cpu_init();
    linux_init();
    if (paging_ok()) {
        ksnprintf(msg, sizeof msg, "slop-linux: paging on, ring 3 ready, %u MiB for Linux programs", frames_total() / 256);
        ok(msg);
        if (fs_lookup("/bin/busybox")) ok("slop-linux: found BusyBox. Real Linux programs: go.");
    } else kputs("[ MEH  ] slop-linux: not enough RAM for Linux programs\n");
    kstrlcpy(fs_cwd, "/home", FS_PATH);
    ok("slopsh: ready to slop");

    if (fb_ok && strstr(cmdline, "desktop")) {
        ok("SlopDE: desktop is up (the shell lives in the Terminal window)");
        de_start();
        shell_banner();
    }
    fs_node *motd = fs_lookup("/etc/motd");
    kputc('\n');
    if (motd) kputs(motd->data);
    else kputs("Type 'help' for commands.\n");
    kputc('\n');
    shell_run();
}
