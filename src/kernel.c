/* SlopOS kernel: VGA text console mirrored to COM1, polled PS/2 + serial
 * input, and a tiny shell. No interrupts, no paging, no regrets. */
#include <stdint.h>
#include <stddef.h>

/* ---------- port I/O ---------- */
static inline void outb(uint16_t p, uint8_t v) { __asm__ volatile("outb %0,%1" :: "a"(v), "Nd"(p)); }
static inline uint8_t inb(uint16_t p) { uint8_t v; __asm__ volatile("inb %1,%0" : "=a"(v) : "Nd"(p)); return v; }
static inline void outw(uint16_t p, uint16_t v) { __asm__ volatile("outw %0,%1" :: "a"(v), "Nd"(p)); }
static inline uint64_t rdtsc(void) { uint32_t lo, hi; __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi)); return ((uint64_t)hi << 32) | lo; }

/* ---------- string helpers ---------- */
static int kstrcmp(const char *a, const char *b) { while (*a && *a == *b) { a++; b++; } return (uint8_t)*a - (uint8_t)*b; }
static int kstrncmp(const char *a, const char *b, size_t n) { while (n && *a && *a == *b) { a++; b++; n--; } return n ? (uint8_t)*a - (uint8_t)*b : 0; }

/* ---------- serial (COM1) ---------- */
#define COM1 0x3F8
static void serial_init(void) {
    outb(COM1 + 1, 0x00); outb(COM1 + 3, 0x80); outb(COM1 + 0, 0x03);
    outb(COM1 + 1, 0x00); outb(COM1 + 3, 0x03); outb(COM1 + 2, 0xC7); outb(COM1 + 4, 0x0B);
}
static void serial_putc(char c) { while (!(inb(COM1 + 5) & 0x20)) {} outb(COM1, (uint8_t)c); }
static int serial_getc(void) { return (inb(COM1 + 5) & 1) ? inb(COM1) : -1; }

/* ---------- VGA text console ---------- */
#define VGA_W 80
#define VGA_H 25
static volatile uint16_t *const vga = (uint16_t *)0xB8000;
static size_t row, col;
static uint8_t color = 0x0A; /* light green on black: the colour of slop */

static void vga_cursor(void) {
    uint16_t pos = (uint16_t)(row * VGA_W + col);
    outb(0x3D4, 0x0F); outb(0x3D5, pos & 0xFF);
    outb(0x3D4, 0x0E); outb(0x3D5, pos >> 8);
}
static void vga_clear(void) {
    for (size_t i = 0; i < VGA_W * VGA_H; i++) vga[i] = (uint16_t)color << 8 | ' ';
    row = col = 0; vga_cursor();
}
static void vga_scroll(void) {
    for (size_t i = 0; i < VGA_W * (VGA_H - 1); i++) vga[i] = vga[i + VGA_W];
    for (size_t i = 0; i < VGA_W; i++) vga[VGA_W * (VGA_H - 1) + i] = (uint16_t)color << 8 | ' ';
    row = VGA_H - 1;
}
static void putc(char c) {
    serial_putc(c == '\n' ? '\r' : c);
    if (c == '\n') serial_putc('\n');
    if (c == '\n') { col = 0; row++; }
    else if (c == '\b') {
        if (col) { col--; vga[row * VGA_W + col] = (uint16_t)color << 8 | ' '; }
        serial_putc(' '); serial_putc('\b');
    } else {
        vga[row * VGA_W + col] = (uint16_t)color << 8 | (uint8_t)c;
        if (++col == VGA_W) { col = 0; row++; }
    }
    if (row == VGA_H) vga_scroll();
    vga_cursor();
}
static void puts(const char *s) { while (*s) putc(*s++); }
static void putu(uint32_t n) { char b[11]; int i = 10; b[i] = 0; do { b[--i] = '0' + n % 10; n /= 10; } while (n); puts(&b[i]); }

/* ---------- PS/2 keyboard (scancode set 1, polled) ---------- */
static const char sc_lower[128] = {
    0, 27, '1','2','3','4','5','6','7','8','9','0','-','=','\b','\t',
    'q','w','e','r','t','y','u','i','o','p','[',']','\n', 0,
    'a','s','d','f','g','h','j','k','l',';','\'','`', 0, '\\',
    'z','x','c','v','b','n','m',',','.','/', 0, '*', 0, ' ',
};
static const char sc_upper[128] = {
    0, 27, '!','@','#','$','%','^','&','*','(',')','_','+','\b','\t',
    'Q','W','E','R','T','Y','U','I','O','P','{','}','\n', 0,
    'A','S','D','F','G','H','J','K','L',':','"','~', 0, '|',
    'Z','X','C','V','B','N','M','<','>','?', 0, '*', 0, ' ',
};
static int shift;
static int kbd_getc(void) {
    if (!(inb(0x64) & 1)) return -1;
    uint8_t sc = inb(0x60);
    if (sc == 0x2A || sc == 0x36) { shift = 1; return -1; }
    if (sc == 0xAA || sc == 0xB6) { shift = 0; return -1; }
    if (sc & 0x80) return -1;
    char c = shift ? sc_upper[sc] : sc_lower[sc];
    return c ? c : -1;
}
static char getc(void) {
    for (;;) {
        int c = kbd_getc();
        if (c < 0) c = serial_getc();
        if (c == '\r') c = '\n';
        if (c == 127) c = '\b';
        if (c >= 0) return (char)c;
        __asm__ volatile("pause");
    }
}
static size_t readline(char *buf, size_t max) {
    size_t n = 0;
    for (;;) {
        char c = getc();
        if (c == '\n') { putc('\n'); buf[n] = 0; return n; }
        if (c == '\b') { if (n) { n--; putc('\b'); } continue; }
        if (c >= 32 && c < 127 && n + 1 < max) { buf[n++] = c; putc(c); }
    }
}

/* ---------- entropy-free randomness ---------- */
static uint32_t rng_state;
static uint32_t rnd(void) { rng_state ^= rng_state << 13; rng_state ^= rng_state >> 17; rng_state ^= rng_state << 5; return rng_state; }

/* ---------- shell ---------- */
static uint64_t boot_tsc;
static uint32_t mem_kb;

static const char *slop_a[] = { "synergistic", "blockchain-native", "AI-powered", "quantum", "artisanal", "web-scale", "serverless", "hyper-local" };
static const char *slop_b[] = { "paradigm", "kernel", "vibe", "pipeline", "thought-leadership", "monolith", "microservice", "content" };
static const char *slop_c[] = { "for the enterprise.", "that nobody asked for.", "at scale.", "with zero tests.", "in production.", "generated in 3 seconds." };
#define N(a) (sizeof(a) / sizeof((a)[0]))

static void cmd_help(void) {
    puts("Commands:\n"
         "  help         show this\n"
         "  clear        clear the screen\n"
         "  echo <text>  print text\n"
         "  slop [n]     generate n units of premium slop\n"
         "  color        cycle the console colour\n"
         "  mem          memory reported by the bootloader\n"
         "  uptime       very approximate cycles since boot\n"
         "  about        what is this\n"
         "  reboot       reboot\n"
         "  halt         power off (QEMU) or halt\n");
}
static void cmd_slop(const char *arg) {
    uint32_t n = 0;
    while (*arg >= '0' && *arg <= '9') n = n * 10 + (uint32_t)(*arg++ - '0');
    if (n == 0) n = 1;
    if (n > 20) n = 20;
    while (n--) {
        puts("> Introducing: "); puts(slop_a[rnd() % N(slop_a)]); putc(' ');
        puts(slop_b[rnd() % N(slop_b)]); putc(' '); puts(slop_c[rnd() % N(slop_c)]); putc('\n');
    }
}
static void cmd_reboot(void) {
    while (inb(0x64) & 2) {}
    outb(0x64, 0xFE);
    for (;;) __asm__ volatile("hlt");
}
static void cmd_halt(void) {
    puts("It is now safe to turn off your computer.\n");
    outw(0x604, 0x2000);   /* QEMU (q35/i440fx with ACPI) */
    outw(0xB004, 0x2000);  /* older QEMU / Bochs */
    for (;;) __asm__ volatile("cli; hlt");
}
static void run(char *line) {
    while (*line == ' ') line++;
    if (!*line) return;
    if (!kstrcmp(line, "help")) cmd_help();
    else if (!kstrcmp(line, "clear")) vga_clear();
    else if (!kstrncmp(line, "echo", 4) && (line[4] == ' ' || !line[4])) { puts(line[4] ? line + 5 : ""); putc('\n'); }
    else if (!kstrncmp(line, "slop", 4) && (line[4] == ' ' || !line[4])) cmd_slop(line[4] ? line + 5 : "");
    else if (!kstrcmp(line, "color")) { color = (uint8_t)((color % 15) + 1); puts("New colour, same slop.\n"); }
    else if (!kstrcmp(line, "mem")) { puts("Memory: "); putu(mem_kb / 1024); puts(" MiB\n"); }
    else if (!kstrcmp(line, "uptime")) { puts("Mega-cycles since boot: "); putu((uint32_t)((rdtsc() - boot_tsc) >> 20)); putc('\n'); }
    else if (!kstrcmp(line, "about")) puts("SlopOS 0.1 - a hobby x86 kernel. Ring 0, no MMU games, all vibes.\n");
    else if (!kstrcmp(line, "reboot")) cmd_reboot();
    else if (!kstrcmp(line, "halt")) cmd_halt();
    else { puts("slopsh: command not found: "); puts(line); putc('\n'); }
}

struct multiboot_info { uint32_t flags, mem_lower, mem_upper; };

void kmain(uint32_t magic, const struct multiboot_info *mbi) {
    serial_init();
    vga_clear();
    boot_tsc = rdtsc();
    rng_state = (uint32_t)boot_tsc | 1;
    if (magic == 0x2BADB002 && (mbi->flags & 1)) mem_kb = mbi->mem_lower + mbi->mem_upper;

    puts("  ____  _              ___  ____\n"
         " / ___|| | ___  _ __  / _ \\/ ___|\n"
         " \\___ \\| |/ _ \\| '_ \\| | | \\___ \\\n"
         "  ___) | | (_) | |_) | |_| |___) |\n"
         " |____/|_|\\___/| .__/ \\___/|____/\n"
         "               |_|   v0.1\n\n");
    if (magic != 0x2BADB002) puts("warning: not booted by a Multiboot loader\n");
    puts("Type 'help' for commands.\n\n");

    char line[128];
    for (;;) {
        puts("slop> ");
        readline(line, sizeof line);
        run(line);
    }
}
