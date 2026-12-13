/* SlopOS console: VGA text mode mirrored to COM1, keyboard + serial input. */
#include "console.h"
#include "io.h"
#include "lib.h"

/* ---------- serial ---------- */
#define COM1 0x3F8
static void serial_init(void) {
    outb(COM1 + 1, 0x00); outb(COM1 + 3, 0x80); outb(COM1 + 0, 0x01); /* 115200 baud */
    outb(COM1 + 1, 0x00); outb(COM1 + 3, 0x03); outb(COM1 + 2, 0xC7); outb(COM1 + 4, 0x0B);
}
static void serial_putc(char c) {
    for (int i = 0; i < 100000 && !(inb(COM1 + 5) & 0x20); i++) cpu_relax();
    outb(COM1, (uint8_t)c);
}
static void serial_puts(const char *s) { while (*s) serial_putc(*s++); }
static int serial_getc(void) { return (inb(COM1 + 5) & 1) ? inb(COM1) : -1; }

/* ---------- VGA ---------- */
static volatile uint16_t *const vga = (uint16_t *)0xB8000;
static int row, col;
static uint8_t color = 0x0A;

static void vga_cursor(void) {
    uint16_t pos = (uint16_t)(row * CON_W + col);
    outb(0x3D4, 0x0F); outb(0x3D5, pos & 0xFF);
    outb(0x3D4, 0x0E); outb(0x3D5, pos >> 8);
}
static void vga_scroll(void) {
    for (int i = 0; i < CON_W * (CON_H - 1); i++) vga[i] = vga[i + CON_W];
    for (int i = 0; i < CON_W; i++) vga[CON_W * (CON_H - 1) + i] = (uint16_t)color << 8 | ' ';
    row = CON_H - 1;
}
void console_clear(void) {
    for (int i = 0; i < CON_W * CON_H; i++) vga[i] = (uint16_t)color << 8 | ' ';
    row = col = 0;
    vga_cursor();
    serial_puts("\x1b[2J\x1b[H");
}
void console_goto(int x, int y) {
    if (x < 0) x = 0;
    if (x >= CON_W) x = CON_W - 1;
    if (y < 0) y = 0;
    if (y >= CON_H) y = CON_H - 1;
    col = x; row = y;
    vga_cursor();
    char b[16];
    ksnprintf(b, sizeof b, "\x1b[%d;%dH", y + 1, x + 1);
    serial_puts(b);
}
void console_set_color(uint8_t c) { color = c ? c : 0x07; }
uint8_t console_get_color(void) { return color; }
void console_init(void) { serial_init(); console_clear(); }

void kputc(char c) {
    if (c == '\n') { serial_putc('\r'); serial_putc('\n'); col = 0; row++; }
    else if (c == '\b') {
        if (col) { col--; vga[row * CON_W + col] = (uint16_t)color << 8 | ' '; }
        serial_puts("\b \b");
    } else if (c == '\t') {
        do kputc(' '); while (col % 4);
        return;
    } else {
        serial_putc(c);
        vga[row * CON_W + col] = (uint16_t)color << 8 | (uint8_t)c;
        if (++col == CON_W) { col = 0; row++; }
    }
    if (row >= CON_H) vga_scroll();
    vga_cursor();
}
void kputs(const char *s) { while (*s) kputc(*s++); }
static void kout(char c, void *ctx) { (void)ctx; kputc(c); }
void kprintf(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    kvformat(kout, 0, fmt, ap);
    va_end(ap);
}

/* ---------- PS/2 keyboard, scancode set 1 ---------- */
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
static int shift, ctrl, caps, ext;
static int kbd_read(void) {
    uint8_t st = inb(0x64);
    if (!(st & 1)) return -1;
    uint8_t sc = inb(0x60);
    if (st & 0x20) return -1;              /* mouse byte */
    if (sc == 0xE0) { ext = 1; return -1; }
    int e = ext; ext = 0;
    if (sc == 0x1D) { ctrl = 1; return -1; }
    if (sc == 0x9D) { ctrl = 0; return -1; }
    if (e) return -1;                      /* arrows etc: not yet */
    if (sc == 0x2A || sc == 0x36) { shift = 1; return -1; }
    if (sc == 0xAA || sc == 0xB6) { shift = 0; return -1; }
    if (sc == 0x3A) { caps = !caps; return -1; }
    if (sc & 0x80) return -1;
    char c = shift ? sc_upper[sc] : sc_lower[sc];
    if (caps && c >= 'a' && c <= 'z') c -= 32;
    else if (caps && c >= 'A' && c <= 'Z') c += 32;
    if (ctrl && (c | 32) >= 'a' && (c | 32) <= 'z') return (c | 32) - 'a' + 1;
    return c ? c : -1;
}

/* ---------- input queue ---------- */
static char ibuf[256];
static unsigned ih, it;
static int brk;
static void push(int c) {
    if (c == 3) { brk = 1; ih = it = 0; return; }
    if (((ih + 1) & 255) != it) { ibuf[ih] = (char)c; ih = (ih + 1) & 255; }
}
void console_poll(void) {
    int c;
    while ((c = kbd_read()) >= 0) push(c);
    while ((c = serial_getc()) >= 0) {
        if (c == '\r') c = '\n';
        if (c == 127) c = '\b';
        push(c);
    }
}
int console_trygetc(void) {
    console_poll();
    if (it == ih) return -1;
    int c = (uint8_t)ibuf[it];
    it = (it + 1) & 255;
    return c;
}
char console_getc(void) {
    int c;
    while ((c = console_trygetc()) < 0) cpu_relax();
    return (char)c;
}
int console_break(void) {
    console_poll();
    if (brk) { brk = 0; return 1; }
    return 0;
}
int console_readline(char *buf, size_t max) {
    size_t n = 0;
    brk = 0;
    for (;;) {
        int c = console_trygetc();
        if (brk) { brk = 0; kputs("^C\n"); buf[0] = 0; return -1; }
        if (c < 0) { cpu_relax(); continue; }
        if (c == '\n') { kputc('\n'); buf[n] = 0; return (int)n; }
        if (c == '\b') { if (n) { n--; kputc('\b'); } continue; }
        if (c == '\t') c = ' ';
        if (c >= 32 && c < 127 && n + 1 < max) { buf[n++] = (char)c; kputc((char)c); }
    }
}
