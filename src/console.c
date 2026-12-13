/* SlopOS console: a grid of character cells shown on VGA text mode, the
 * framebuffer, or a SlopDE terminal window, mirrored to COM1; keyboard,
 * mouse and serial input. */
#include "console.h"
#include "io.h"
#include "lib.h"
#include "fb.h"
#include "de.h"
#include "timer.h"

int con_w = 80, con_h = 25;
uint16_t con_cells[CON_MAXW * CON_MAXH];
int con_cx, con_cy;
static int mode = CON_VGA;
static uint8_t color = 0x0A;
static uint8_t dirty_rows[CON_MAXH];
static int any_dirty;
static uint32_t last_flush;

static const uint32_t palette[16] = {
    0x0c0c0c, 0x0037da, 0x13a10e, 0x3a96dd, 0xc50f1f, 0x881798, 0xc19c00, 0xcccccc,
    0x767676, 0x3b78ff, 0x16c60c, 0x61d6d6, 0xe74856, 0xb4009e, 0xf9f1a5, 0xf2f2f2,
};
uint32_t console_rgb(int i) { return palette[i & 15]; }

/* ---------- serial ---------- */
#define COM1 0x3F8
static void serial_init(void) {
    outb(COM1 + 1, 0x00); outb(COM1 + 3, 0x80); outb(COM1 + 0, 0x01);
    outb(COM1 + 1, 0x00); outb(COM1 + 3, 0x03); outb(COM1 + 2, 0xC7); outb(COM1 + 4, 0x0B);
}
static void serial_putc(char c) {
    for (int i = 0; i < 100000 && !(inb(COM1 + 5) & 0x20); i++) cpu_relax();
    outb(COM1, (uint8_t)c);
}
void serial_write(const char *s) { while (*s) serial_putc(*s++); }
static int serial_getc(void) { return (inb(COM1 + 5) & 1) ? inb(COM1) : -1; }

/* ---------- display ---------- */
static volatile uint16_t *const vga = (uint16_t *)0xB8000;

static void vga_cursor(void) {
    if (mode != CON_VGA) return;
    uint16_t pos = (uint16_t)(con_cy * 80 + con_cx);
    outb(0x3D4, 0x0F); outb(0x3D5, pos & 0xFF);
    outb(0x3D4, 0x0E); outb(0x3D5, pos >> 8);
}
static void set_cell(int x, int y, uint16_t v) {
    con_cells[y * con_w + x] = v;
    if (mode == CON_VGA) vga[y * 80 + x] = v;
    else { dirty_rows[y] = 1; any_dirty = 1; }
}
static void touch(void) {
    if (mode == CON_TERM) de_term_changed();
}
static void cursor_moved(void) {
    if (mode == CON_FB) { dirty_rows[con_cy] = 1; any_dirty = 1; }
    vga_cursor();
}
/* framebuffer mode: render dirty rows */
static int fb_ox, fb_oy, fb_cur_row = -1;
void console_flush(void) {
    last_flush = timer_ms();
    if (mode != CON_FB || !any_dirty) return;
    gctx g = g_screen();
    int miny = CON_MAXH, maxy = -1;
    if (fb_cur_row >= 0 && fb_cur_row < con_h) dirty_rows[fb_cur_row] = 1;
    for (int y = 0; y < con_h; y++) {
        if (!dirty_rows[y]) continue;
        dirty_rows[y] = 0;
        if (y < miny) miny = y;
        if (y > maxy) maxy = y;
        for (int x = 0; x < con_w; x++) {
            uint16_t v = con_cells[y * con_w + x];
            g_mono(&g, fb_ox + x * 8, fb_oy + y * 16, (unsigned char)(v & 0xFF), palette[(v >> 8) & 15], palette[(v >> 12) & 15]);
        }
    }
    /* cursor: an underline */
    g_fill(&g, fb_ox + con_cx * 8, fb_oy + con_cy * 16 + 13, 8, 2, palette[color & 15]);
    if (con_cy < miny) miny = con_cy;
    if (con_cy > maxy) maxy = con_cy;
    fb_cur_row = con_cy;
    any_dirty = 0;
    fb_present_rect(0, fb_oy + miny * 16, fb_w, (maxy - miny + 1) * 16);
}
static void scroll(void) {
    memmove(con_cells, con_cells + con_w, (size_t)con_w * (con_h - 1) * 2);
    for (int x = 0; x < con_w; x++) con_cells[(con_h - 1) * con_w + x] = (uint16_t)(color << 8 | ' ');
    if (mode == CON_VGA) for (int i = 0; i < 80 * 25; i++) vga[i] = con_cells[i];
    else { for (int y = 0; y < con_h; y++) dirty_rows[y] = 1; any_dirty = 1; }
    con_cy = con_h - 1;
}
void console_clear(void) {
    for (int i = 0; i < con_w * con_h; i++) con_cells[i] = (uint16_t)(color << 8 | ' ');
    if (mode == CON_VGA) for (int i = 0; i < 80 * 25; i++) vga[i] = con_cells[i];
    for (int y = 0; y < con_h; y++) dirty_rows[y] = 1;
    any_dirty = 1;
    con_cx = con_cy = 0;
    cursor_moved();
    if (mode == CON_FB) { gctx g = g_screen(); g_fill(&g, 0, 0, fb_w, fb_h, palette[(color >> 4) & 15]); fb_present(); }
    touch();
    serial_write("\x1b[2J\x1b[H");
}
void console_set_mode(int m, int w, int h) {
    mode = m;
    con_w = w > CON_MAXW ? CON_MAXW : w;
    con_h = h > CON_MAXH ? CON_MAXH : h;
    if (m == CON_FB) { fb_ox = (fb_w - con_w * 8) / 2; fb_oy = (fb_h - con_h * 16) / 2; }
    fb_cur_row = -1;
    console_clear();
}
int console_mode(void) { return mode; }
void console_goto(int x, int y) {
    if (x < 0) x = 0;
    if (x >= con_w) x = con_w - 1;
    if (y < 0) y = 0;
    if (y >= con_h) y = con_h - 1;
    if (mode == CON_FB) dirty_rows[con_cy] = 1;
    con_cx = x; con_cy = y;
    cursor_moved();
    touch();
    char b[16];
    ksnprintf(b, sizeof b, "\x1b[%d;%dH", y + 1, x + 1);
    serial_write(b);
}
void console_set_color(uint8_t c) { color = c ? c : 0x07; }
uint8_t console_get_color(void) { return color; }
void console_init(void) { serial_init(); console_set_mode(CON_VGA, 80, 25); }

/* ---------- ANSI/VT100 escape sequences (what Linux programs speak) ---------- */
static int ansi_st, ansi_par[16], ansi_np;
static char ansi_priv;
static int sav_x, sav_y;
static int ansi_rev;
static uint16_t *alt_cells;
static int alt_x, alt_y;
static const uint8_t ansi2vga[8] = { 0, 4, 2, 6, 1, 5, 3, 7 };
static void mark_all(void) {
    if (mode == CON_VGA) for (int i = 0; i < 80 * 25 && i < con_w * con_h; i++) vga[i] = con_cells[i];
    else { for (int y = 0; y < con_h; y++) dirty_rows[y] = 1; any_dirty = 1; }
}
static void erase(int from, int to) {          /* cell indexes, inclusive-exclusive */
    for (int i = from; i < to; i++) set_cell(i % con_w, i / con_w, (uint16_t)(color << 8 | ' '));
}
static void scroll_rows(int top, int bot, int n) {   /* n > 0: up, n < 0: down, within rows [top, bot] */
    int h = bot - top + 1;
    if (n > h) n = h;
    if (n < -h) n = -h;
    if (n > 0) {
        memmove(con_cells + top * con_w, con_cells + (top + n) * con_w, (size_t)con_w * (h - n) * 2);
        for (int i = (bot - n + 1) * con_w; i < (bot + 1) * con_w; i++) con_cells[i] = (uint16_t)(color << 8 | ' ');
    } else if (n < 0) {
        n = -n;
        memmove(con_cells + (top + n) * con_w, con_cells + top * con_w, (size_t)con_w * (h - n) * 2);
        for (int i = top * con_w; i < (top + n) * con_w; i++) con_cells[i] = (uint16_t)(color << 8 | ' ');
    }
    mark_all();
}
static void sgr(int n) {
    int fg = color & 15, bg = (color >> 4) & 15;
    if (ansi_rev) { int t = fg; fg = bg; bg = t; }
    if (n == 0) { fg = 7; bg = 0; ansi_rev = 0; }
    else if (n == 1) fg |= 8;
    else if (n == 2 || n == 22) fg &= 7;
    else if (n == 7) ansi_rev = 1;
    else if (n == 27) ansi_rev = 0;
    else if (n >= 30 && n <= 37) fg = (fg & 8) | ansi2vga[n - 30];
    else if (n == 39) fg = (fg & 8) | 7;
    else if (n >= 40 && n <= 47) bg = ansi2vga[n - 40];
    else if (n == 49) bg = 0;
    else if (n >= 90 && n <= 97) fg = 8 | ansi2vga[n - 90];
    else if (n >= 100 && n <= 107) bg = 8 | ansi2vga[n - 100];
    if (ansi_rev) { int t = fg; fg = bg; bg = t; }
    color = (uint8_t)(bg << 4 | fg);
    if (!color) color = 0x07;
}
static void ansi_csi(char f) {
    int p0 = ansi_np ? ansi_par[0] : 0, p1 = ansi_np > 1 ? ansi_par[1] : 0;
    int n1 = p0 ? p0 : 1;
    if (ansi_priv == '?') {
        if ((f == 'h' || f == 'l') && (p0 == 1049 || p0 == 47 || p0 == 1047)) {
            if (f == 'h' && !alt_cells) {
                alt_cells = kmalloc(sizeof con_cells);
                if (alt_cells) { memcpy(alt_cells, con_cells, sizeof con_cells); alt_x = con_cx; alt_y = con_cy; erase(0, con_w * con_h); }
            } else if (f == 'l' && alt_cells) {
                memcpy(con_cells, alt_cells, sizeof con_cells);
                kfree(alt_cells); alt_cells = 0;
                con_cx = alt_x; con_cy = alt_y;
                mark_all();
            }
        }
        return;                                 /* cursor visibility & friends: ignored */
    }
    if (ansi_priv) return;
    int cell = con_cy * con_w + con_cx;
    switch (f) {
    case 'H': case 'f': con_cy = (p0 ? p0 : 1) - 1; con_cx = (p1 ? p1 : 1) - 1; break;
    case 'A': con_cy -= n1; break;
    case 'B': case 'e': con_cy += n1; break;
    case 'C': case 'a': con_cx += n1; break;
    case 'D': con_cx -= n1; break;
    case 'E': con_cy += n1; con_cx = 0; break;
    case 'F': con_cy -= n1; con_cx = 0; break;
    case 'G': case '`': con_cx = n1 - 1; break;
    case 'd': con_cy = n1 - 1; break;
    case 'J':
        if (p0 == 0) erase(cell, con_w * con_h);
        else if (p0 == 1) erase(0, cell + 1);
        else erase(0, con_w * con_h);
        break;
    case 'K':
        if (p0 == 0) erase(cell, (con_cy + 1) * con_w);
        else if (p0 == 1) erase(con_cy * con_w, cell + 1);
        else erase(con_cy * con_w, (con_cy + 1) * con_w);
        break;
    case 'L': scroll_rows(con_cy, con_h - 1, -n1); break;
    case 'M': scroll_rows(con_cy, con_h - 1, n1); break;
    case 'S': scroll_rows(0, con_h - 1, n1); break;
    case 'T': scroll_rows(0, con_h - 1, -n1); break;
    case 'P': case '@': {
        uint16_t *row = con_cells + con_cy * con_w;
        int k = n1 > con_w - con_cx ? con_w - con_cx : n1;
        if (f == 'P') { memmove(row + con_cx, row + con_cx + k, (size_t)(con_w - con_cx - k) * 2); for (int x = con_w - k; x < con_w; x++) row[x] = (uint16_t)(color << 8 | ' '); }
        else { memmove(row + con_cx + k, row + con_cx, (size_t)(con_w - con_cx - k) * 2); for (int x = con_cx; x < con_cx + k; x++) row[x] = (uint16_t)(color << 8 | ' '); }
        mark_all();
        break;
    }
    case 'X': erase(cell, cell + (n1 < con_w - con_cx ? n1 : con_w - con_cx)); break;
    case 'm':
        if (!ansi_np) sgr(0);
        for (int i = 0; i < ansi_np; i++) {
            if ((ansi_par[i] == 38 || ansi_par[i] == 48) && i + 2 < ansi_np && ansi_par[i + 1] == 5) {
                int c = ansi_par[i + 2];
                if (c < 16) sgr((ansi_par[i] == 38 ? (c < 8 ? 30 : 82) : (c < 8 ? 40 : 92)) + c);
                i += 2;
            } else if ((ansi_par[i] == 38 || ansi_par[i] == 48) && i + 1 < ansi_np && ansi_par[i + 1] == 2) i += 4;
            else sgr(ansi_par[i]);
        }
        break;
    case 's': sav_x = con_cx; sav_y = con_cy; break;
    case 'u': con_cx = sav_x; con_cy = sav_y; break;
    case 'n':
        if (p0 == 6) {
            char b[24];
            ksnprintf(b, sizeof b, "\x1b[%d;%dR", con_cy + 1, con_cx + 1);
            for (char *q = b; *q; q++) console_push((uint8_t)*q);
        }
        break;
    }
    if (con_cx < 0) con_cx = 0;
    if (con_cx >= con_w) con_cx = con_w - 1;
    if (con_cy < 0) con_cy = 0;
    if (con_cy >= con_h) con_cy = con_h - 1;
}
/* returns 1 if c was part of an escape sequence */
static int ansi_feed(char c) {
    if (!ansi_st) {
        if (c != 27) return 0;
        ansi_st = 1;
        return 1;
    }
    if (ansi_st == 1) {
        if (c == '[') { ansi_st = 2; ansi_np = 0; ansi_priv = 0; memset(ansi_par, 0, sizeof ansi_par); return 1; }
        if (c == '(' || c == ')' || c == '#') { ansi_st = 3; return 1; }
        if (c == ']') { ansi_st = 4; return 1; }
        ansi_st = 0;
        if (c == '7') { sav_x = con_cx; sav_y = con_cy; }
        else if (c == '8') { con_cx = sav_x; con_cy = sav_y; }
        else if (c == 'M') { if (con_cy == 0) scroll_rows(0, con_h - 1, -1); else con_cy--; }
        else if (c == 'D') { if (con_cy == con_h - 1) scroll_rows(0, con_h - 1, 1); else con_cy++; }
        else if (c == 'E') { con_cx = 0; if (con_cy == con_h - 1) scroll_rows(0, con_h - 1, 1); else con_cy++; }
        else if (c == 'c') { color = 0x07; console_clear(); }
        return 1;
    }
    if (ansi_st == 3) { ansi_st = 0; return 1; }
    if (ansi_st == 4) { if (c == 7 || c == 27) ansi_st = c == 27 ? 1 : 0; return 1; }   /* OSC: title etc., ignored */
    /* CSI */
    if (c >= '0' && c <= '9') { if (!ansi_np) ansi_np = 1; ansi_par[ansi_np - 1] = ansi_par[ansi_np - 1] * 10 + (c - '0'); return 1; }
    if (c == ';') { if (!ansi_np) ansi_np = 1; if (ansi_np < 16) ansi_np++; return 1; }
    if (c == '?' || c == '>' || c == '=' || c == '!') { ansi_priv = c; return 1; }
    if (c >= 0x40 && c <= 0x7e) { ansi_st = 0; ansi_csi(c); return 1; }
    return 1;                                   /* intermediate bytes: keep going */
}

void kputc(char c) {
    if (mode == CON_FB) dirty_rows[con_cy] = 1;
    if (ansi_st || c == 27) {
        serial_putc(c);
        ansi_feed(c);
        if (mode == CON_FB) dirty_rows[con_cy] = 1;
        cursor_moved();
        touch();
        return;
    }
    if (c == '\n') { serial_putc('\r'); serial_putc('\n'); con_cx = 0; con_cy++; }
    else if (c == '\r') { con_cx = 0; serial_putc('\r'); }
    else if (c == '\b') {                       /* non-destructive: move left */
        if (con_cx) con_cx--;
        else if (con_cy) { con_cy--; con_cx = con_w - 1; }
        serial_putc('\b');
    } else if (c == '\t') {
        do kputc(' '); while (con_cx % 8 && con_cx);
        return;
    } else if ((uint8_t)c < 32 || c == 127) {
        return;                                 /* bell and other control bytes: not drawn */
    } else {
        serial_putc(c);
        set_cell(con_cx, con_cy, (uint16_t)(color << 8 | (uint8_t)c));
        if (++con_cx == con_w) { con_cx = 0; con_cy++; }
    }
    if (con_cy >= con_h) scroll();
    cursor_moved();
    touch();
    if (mode == CON_FB && timer_ms() - last_flush > 40) console_flush();
}
void kputs(const char *s) { while (*s) kputc(*s++); }
static void kout(char c, void *ctx) { (void)ctx; kputc(c); }
void kprintf(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    kvformat(kout, 0, fmt, ap);
    va_end(ap);
}

/* ---------- PS/2 controller: keyboard + mouse ---------- */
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
static int kbd_translate(uint8_t sc) {
    if (sc == 0xE0) { ext = 1; return -1; }
    int e = ext; ext = 0;
    if (sc == 0x1D) { ctrl = 1; return -1; }
    if (sc == 0x9D) { ctrl = 0; return -1; }
    if (e) {
        switch (sc) {
        case 0x48: return K_UP;   case 0x50: return K_DOWN;
        case 0x4B: return K_LEFT; case 0x4D: return K_RIGHT;
        case 0x47: return K_HOME; case 0x4F: return K_END;
        case 0x53: return K_DEL;  case 0x49: return K_PGUP; case 0x51: return K_PGDN;
        case 0x1C: return '\n';   case 0x35: return '/';
        }
        return -1;
    }
    if (sc == 0x2A || sc == 0x36) { shift = 1; return -1; }
    if (sc == 0xAA || sc == 0xB6) { shift = 0; return -1; }
    if (sc == 0x3A) { caps = !caps; return -1; }
    if (sc & 0x80) return -1;
    char c = shift ? sc_upper[sc] : sc_lower[sc];
    if (caps && c >= 'a' && c <= 'z') c -= 32;
    else if (caps && c >= 'A' && c <= 'Z') c += 32;
    if (ctrl && (c | 32) >= 'a' && (c | 32) <= 'z') return (c | 32) - 'a' + 1;
    return c ? (uint8_t)c : -1;
}

static int mouse_ok, mouse_psize = 3;
static uint8_t mpkt[4];
static int midx;
static int ps2_wait_write(void) { for (int i = 0; i < 100000; i++) if (!(inb(0x64) & 2)) return 0; return -1; }
static int ps2_read(void) {
    for (int i = 0; i < 100000; i++) if (inb(0x64) & 1) return inb(0x60);
    return -1;
}
static void mouse_cmd(uint8_t b) {
    ps2_wait_write(); outb(0x64, 0xD4);
    ps2_wait_write(); outb(0x60, b);
    ps2_read(); /* ACK */
}
void mouse_init(void) {
    ps2_wait_write(); outb(0x64, 0xA8);           /* enable aux port */
    ps2_wait_write(); outb(0x64, 0x20);
    int cfg = ps2_read();
    if (cfg < 0) return;
    cfg = (cfg | 0x02) & ~0x20;                    /* aux clock on */
    ps2_wait_write(); outb(0x64, 0x60);
    ps2_wait_write(); outb(0x60, (uint8_t)cfg);
    mouse_cmd(0xF6);                              /* defaults */
    /* the IntelliMouse knock: rates 200, 100, 80 unlock the scroll wheel */
    static const uint8_t knock[] = { 200, 100, 80 };
    for (int i = 0; i < 3; i++) { mouse_cmd(0xF3); mouse_cmd(knock[i]); }
    mouse_cmd(0xF2);
    if (ps2_read() == 3) mouse_psize = 4;
    mouse_cmd(0xF4);                              /* stream on */
    mouse_ok = 1;
}
static void mouse_byte(uint8_t b) {
    if (midx == 0 && !(b & 0x08)) return;          /* resync */
    mpkt[midx++] = b;
    if (midx < mouse_psize) return;
    midx = 0;
    if (mpkt[0] & 0xC0) return;                    /* overflow */
    int dx = mpkt[1] - ((mpkt[0] << 4) & 0x100);
    int dy = mpkt[2] - ((mpkt[0] << 3) & 0x100);
    if (!de_active) return;
    de_mouse(dx, -dy, mpkt[0] & 7);
    if (mouse_psize == 4 && (mpkt[3] & 0x0F)) {
        int dz = mpkt[3] & 0x0F;
        if (dz & 8) dz -= 16;
        de_wheel(dz);
    }
}

/* ---------- input queue ---------- */
static uint8_t ibuf[256];
static unsigned ih, it;
static int brk;
void console_push(int c) {
    if (c == 3) { brk = 1; ih = it = 0; return; }
    if (((ih + 1) & 255) != it) { ibuf[ih] = (uint8_t)c; ih = (ih + 1) & 255; }
}
static void key(int c) {
    if (de_active && de_key(c)) return;   /* the desktop took it */
    console_push(c);
}
static int esc_state;
static void serial_in(int c) {
    if (esc_state == 1) {
        if (c == '[') { esc_state = 2; return; }
        esc_state = 0; console_push(27);
    } else if (esc_state == 2) {
        esc_state = 0;
        switch (c) {
        case 'A': console_push(K_UP); return;    case 'B': console_push(K_DOWN); return;
        case 'C': console_push(K_RIGHT); return; case 'D': console_push(K_LEFT); return;
        case 'H': console_push(K_HOME); return;  case 'F': console_push(K_END); return;
        case '3': esc_state = 3; return;
        }
        return;
    } else if (esc_state == 3) { esc_state = 0; if (c == '~') console_push(K_DEL); return; }
    if (c == 27) { esc_state = 1; return; }
    if (c == '\r') c = '\n';
    if (c == 127) c = '\b';
    console_push(c);
}
static int polling;
void console_poll(void) {
    if (polling) return;
    polling = 1;
    uint8_t st;
    while ((st = inb(0x64)) & 1) {
        uint8_t b = inb(0x60);
        if (st & 0x20) { if (mouse_ok) mouse_byte(b); }
        else { int c = kbd_translate(b); if (c >= 0) key(c); }
    }
    int c;
    while ((c = serial_getc()) >= 0) serial_in(c);
    if (esc_state == 1) { esc_state = 0; console_push(27); }
    if (de_active) de_tick();
    else if (any_dirty) console_flush();
    polling = 0;
}
int console_trygetc(void) {
    console_poll();
    if (it == ih) return -1;
    int c = ibuf[it];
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

/* ---------- line editor ---------- */
#define HIST 32
static char hist[HIST][256];
static int hist_n;

static void rl_redraw_tail(const char *buf, int pos, int len, int erase) {
    for (int i = pos; i < len; i++) kputc(buf[i]);
    for (int i = 0; i < erase; i++) kputc(' ');
    for (int i = 0; i < len - pos + erase; i++) kputc('\b');
}
static void rl_replace(char *buf, int *pos, int *len, const char *s, size_t max) {
    while (*pos > 0) { kputc('\b'); (*pos)--; }
    int old = *len;
    kstrlcpy(buf, s, max);
    *len = (int)strlen(buf);
    *pos = *len;
    for (int i = 0; i < *len; i++) kputc(buf[i]);
    int extra = old > *len ? old - *len : 0;
    for (int i = 0; i < extra; i++) kputc(' ');
    for (int i = 0; i < extra; i++) kputc('\b');
}
int console_readline_ex(char *buf, size_t max, const rl_opts *o) {
    int len = 0, pos = 0, hpos = hist_n, tabs = 0;
    char saved[256] = "";
    buf[0] = 0;
    brk = 0;
    for (;;) {
        int c = console_trygetc();
        if (brk) { brk = 0; kputs("^C\n"); buf[0] = 0; return -1; }
        if (c < 0) { cpu_relax(); continue; }
        if (c != '\t') tabs = 0;
        if (c == '\n') {
            for (; pos < len; pos++) kputc(buf[pos]);
            kputc('\n');
            buf[len] = 0;
            if (o && o->history && len && (!hist_n || strcmp(hist[(hist_n - 1) % HIST], buf))) {
                kstrlcpy(hist[hist_n % HIST], buf, sizeof hist[0]);
                hist_n++;
            }
            return len;
        }
        if (c == '\b') {
            if (!pos) continue;
            memmove(buf + pos - 1, buf + pos, (size_t)(len - pos));
            pos--; len--;
            kputc('\b');
            rl_redraw_tail(buf, pos, len, 1);
            continue;
        }
        if (c == K_DEL || c == 4) {
            if (pos == len) continue;
            memmove(buf + pos, buf + pos + 1, (size_t)(len - pos - 1));
            len--;
            rl_redraw_tail(buf, pos, len, 1);
            continue;
        }
        if (c == K_LEFT || c == 2) { if (pos) { pos--; kputc('\b'); } continue; }
        if (c == K_RIGHT || c == 6) { if (pos < len) kputc(buf[pos++]); continue; }
        if (c == K_HOME || c == 1) { while (pos) { pos--; kputc('\b'); } continue; }
        if (c == K_END || c == 5) { while (pos < len) kputc(buf[pos++]); continue; }
        if (c == 21) { /* Ctrl-U: kill line */
            buf[len] = 0;
            rl_replace(buf, &pos, &len, "", max);
            continue;
        }
        if ((c == K_UP || c == K_DOWN) && o && o->history) {
            int lo = hist_n > HIST ? hist_n - HIST : 0;
            buf[len] = 0;
            if (c == K_UP) {
                if (hpos <= lo) continue;
                if (hpos == hist_n) kstrlcpy(saved, buf, sizeof saved);
                hpos--;
                rl_replace(buf, &pos, &len, hist[hpos % HIST], max);
            } else {
                if (hpos >= hist_n) continue;
                hpos++;
                rl_replace(buf, &pos, &len, hpos == hist_n ? saved : hist[hpos % HIST], max);
            }
            continue;
        }
        if (c == '\t' && o && o->complete) {
            if (pos != len) continue;
            buf[len] = 0;
            int ws = len;
            while (ws > 0 && buf[ws - 1] != ' ') ws--;
            static char cand[48][64];
            int n = o->complete(buf, ws, cand, 48);
            if (!n) continue;
            /* longest common prefix */
            int common = (int)strlen(cand[0]);
            for (int i = 1; i < n; i++) {
                int k = 0;
                while (k < common && cand[i][k] == cand[0][k]) k++;
                common = k;
            }
            int have = len - ws;
            if (common > have) {
                for (int i = have; i < common && len + 1 < (int)max; i++) { buf[len++] = cand[0][i]; kputc(cand[0][i]); }
                pos = len;
                if (n == 1 && cand[0][common - 1] != '/' && len + 1 < (int)max) { buf[len++] = ' '; kputc(' '); pos = len; }
            } else if (++tabs >= 2 && n > 1) {
                kputc('\n');
                for (int i = 0; i < n; i++) kprintf("%s  ", cand[i]);
                kputc('\n');
                if (o->prompt) o->prompt();
                buf[len] = 0;
                kputs(buf);
                tabs = 0;
            }
            continue;
        }
        if (c == '\t') c = ' ';
        if (c >= 32 && c < 127 && len + 1 < (int)max) {
            memmove(buf + pos + 1, buf + pos, (size_t)(len - pos));
            buf[pos] = (char)c;
            len++;
            kputc((char)c);
            pos++;
            if (pos < len) rl_redraw_tail(buf, pos, len, 0);
        }
    }
}
int console_readline(char *buf, size_t max) { return console_readline_ex(buf, max, 0); }
