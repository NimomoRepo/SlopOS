/* SlopDE Terminal: a VT100/linux-console emulator on a pseudo-terminal.
 * Every Terminal window is its own Linux process (slopsh, sh, vi, top...)
 * talking to us through /dev/ptmx. */
#include "de_internal.h"
#include "paths.h"
#include "console.h"
#include "lib.h"
#include <stdlib.h>
#include <unistd.h>
#include <stdio.h>
#include <fcntl.h>
#include <signal.h>
#include <termios.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <errno.h>

#define TPAD 4
#define SB_LINES 1000
#define MAXCOLS 240
#define MAXROWS 100

/* a cell: char (bits 0-7) | fg (8-11) | bg (12-15) */
#define CELL(ch, fg, bg) ((uint16_t)((ch) | (fg) << 8 | (bg) << 12))
static const uint8_t ansi2vga[8] = { 0, 4, 2, 6, 1, 5, 3, 7 };

typedef struct {
    int fd, pid, alive, status, hold;
    int cols, rows;
    uint16_t *scr, *alt;          /* rows*cols; alt = the saved main screen while in the alternate one */
    int alt_cx, alt_cy;
    uint16_t *sb;                 /* scrollback: SB_LINES rows of MAXCOLS */
    int sb_n, sb_head, view;      /* view: how many lines scrolled back */
    int cx, cy, wrapnext, sx, sy;
    int fg, bg, bold, rev, top, bot, cur_vis, app_cursor;
    int st, par[16], np;
    char priv;
    uint32_t u8, u8left;
    char title[48];
} term;

static void term_blank(term *t, uint16_t *row, int n) {
    for (int i = 0; i < n; i++) row[i] = CELL(' ', 7, t->rev ? t->fg : t->bg);
}
static uint16_t attr_cell(term *t, int ch) {
    int fg = t->fg | (t->bold ? 8 : 0), bg = t->bg;
    if (t->rev) { int x = fg; fg = bg; bg = x; }
    return CELL(ch, fg, bg);
}
static void sb_push(term *t, const uint16_t *row) {
    uint16_t *d = t->sb + (size_t)t->sb_head * MAXCOLS;
    int n = t->cols < MAXCOLS ? t->cols : MAXCOLS;
    memcpy(d, row, (size_t)n * 2);
    for (int i = n; i < MAXCOLS; i++) d[i] = CELL(' ', 7, 0);
    t->sb_head = (t->sb_head + 1) % SB_LINES;
    if (t->sb_n < SB_LINES) t->sb_n++;
    if (t->view) t->view = t->view < t->sb_n ? t->view + 1 : t->sb_n;
}
static void scroll_up(term *t, int top, int bot, int n) {
    for (; n > 0; n--) {
        if (top == 0 && !t->alt) sb_push(t, t->scr);
        memmove(t->scr + top * t->cols, t->scr + (top + 1) * t->cols, (size_t)(bot - top) * t->cols * 2);
        term_blank(t, t->scr + bot * t->cols, t->cols);
    }
}
static void scroll_down(term *t, int top, int bot, int n) {
    for (; n > 0; n--) {
        memmove(t->scr + (top + 1) * t->cols, t->scr + top * t->cols, (size_t)(bot - top) * t->cols * 2);
        term_blank(t, t->scr + top * t->cols, t->cols);
    }
}
static void newline(term *t) {
    if (t->cy == t->bot) scroll_up(t, t->top, t->bot, 1);
    else if (t->cy < t->rows - 1) t->cy++;
}
static void erase(term *t, int from, int to) {
    for (int i = from; i < to && i < t->cols * t->rows; i++) t->scr[i] = attr_cell(t, ' ');
}
static void clamp(term *t) {
    if (t->cx < 0) t->cx = 0;
    if (t->cx >= t->cols) t->cx = t->cols - 1;
    if (t->cy < 0) t->cy = 0;
    if (t->cy >= t->rows) t->cy = t->rows - 1;
}
static void reply(term *t, const char *s) { if (t->fd >= 0 && write(t->fd, s, strlen(s)) < 0) {} }

static void sgr(term *t, int n) {
    if (n == 0) { t->fg = 7; t->bg = 0; t->bold = 0; t->rev = 0; }
    else if (n == 1) t->bold = 1;
    else if (n == 2 || n == 22) t->bold = 0;
    else if (n == 7) t->rev = 1;
    else if (n == 27) t->rev = 0;
    else if (n >= 30 && n <= 37) t->fg = ansi2vga[n - 30];
    else if (n == 39) t->fg = 7;
    else if (n >= 40 && n <= 47) t->bg = ansi2vga[n - 40];
    else if (n == 49) t->bg = 0;
    else if (n >= 90 && n <= 97) t->fg = 8 | ansi2vga[n - 90];
    else if (n >= 100 && n <= 107) t->bg = 8 | ansi2vga[n - 100];
}
static void alt_screen(term *t, int on) {
    size_t sz = (size_t)t->cols * t->rows * 2;
    if (on && !t->alt) {
        t->alt = kmalloc(sz);
        if (!t->alt) return;
        memcpy(t->alt, t->scr, sz);
        t->alt_cx = t->cx; t->alt_cy = t->cy;
        erase(t, 0, t->cols * t->rows);
    } else if (!on && t->alt) {
        memcpy(t->scr, t->alt, sz);
        kfree(t->alt); t->alt = 0;
        t->cx = t->alt_cx; t->cy = t->alt_cy;
    }
}
static void csi(term *t, char f) {
    int p0 = t->np ? t->par[0] : 0, p1 = t->np > 1 ? t->par[1] : 0;
    int n1 = p0 ? p0 : 1;
    if (t->priv == '?') {
        for (int i = 0; i < (t->np ? t->np : 1); i++) {
            int p = t->par[i];
            if (f != 'h' && f != 'l') break;
            if (p == 1049 || p == 47 || p == 1047) alt_screen(t, f == 'h');
            else if (p == 25) t->cur_vis = f == 'h';
            else if (p == 1) t->app_cursor = f == 'h';
        }
        return;
    }
    if (t->priv) return;
    int cell = t->cy * t->cols + t->cx;
    t->wrapnext = 0;
    switch (f) {
    case 'H': case 'f': t->cy = (p0 ? p0 : 1) - 1; t->cx = (p1 ? p1 : 1) - 1; break;
    case 'A': t->cy -= n1; break;
    case 'B': case 'e': t->cy += n1; break;
    case 'C': case 'a': t->cx += n1; break;
    case 'D': t->cx -= n1; break;
    case 'E': t->cy += n1; t->cx = 0; break;
    case 'F': t->cy -= n1; t->cx = 0; break;
    case 'G': case '`': t->cx = n1 - 1; break;
    case 'd': t->cy = n1 - 1; break;
    case 'J':
        if (p0 == 0) erase(t, cell, t->cols * t->rows);
        else if (p0 == 1) erase(t, 0, cell + 1);
        else erase(t, 0, t->cols * t->rows);
        break;
    case 'K':
        if (p0 == 0) erase(t, cell, (t->cy + 1) * t->cols);
        else if (p0 == 1) erase(t, t->cy * t->cols, cell + 1);
        else erase(t, t->cy * t->cols, (t->cy + 1) * t->cols);
        break;
    case 'L': if (t->cy >= t->top && t->cy <= t->bot) scroll_down(t, t->cy, t->bot, n1); break;
    case 'M': if (t->cy >= t->top && t->cy <= t->bot) scroll_up(t, t->cy, t->bot, n1); break;
    case 'S': scroll_up(t, t->top, t->bot, n1); break;
    case 'T': scroll_down(t, t->top, t->bot, n1); break;
    case 'P': case '@': {
        uint16_t *row = t->scr + t->cy * t->cols;
        int k = n1 > t->cols - t->cx ? t->cols - t->cx : n1;
        if (f == 'P') { memmove(row + t->cx, row + t->cx + k, (size_t)(t->cols - t->cx - k) * 2); for (int x = t->cols - k; x < t->cols; x++) row[x] = attr_cell(t, ' '); }
        else { memmove(row + t->cx + k, row + t->cx, (size_t)(t->cols - t->cx - k) * 2); for (int x = t->cx; x < t->cx + k; x++) row[x] = attr_cell(t, ' '); }
        break;
    }
    case 'X': erase(t, cell, cell + (n1 < t->cols - t->cx ? n1 : t->cols - t->cx)); break;
    case 'r':
        t->top = (p0 ? p0 : 1) - 1; t->bot = (p1 ? p1 : t->rows) - 1;
        if (t->top < 0 || t->bot >= t->rows || t->top >= t->bot) { t->top = 0; t->bot = t->rows - 1; }
        t->cx = 0; t->cy = 0;
        break;
    case 'm':
        if (!t->np) sgr(t, 0);
        for (int i = 0; i < t->np; i++) {
            int p = t->par[i];
            if ((p == 38 || p == 48) && i + 2 < t->np && t->par[i + 1] == 5) {
                int c = t->par[i + 2];
                if (c < 16) sgr(t, (p == 38 ? (c < 8 ? 30 : 82) : (c < 8 ? 40 : 92)) + c);
                else if (c >= 232) sgr(t, (p == 38 ? 30 : 40) + (c < 244 ? 0 : 7) + 60 * (c >= 238 && c < 244));
                i += 2;
            } else if ((p == 38 || p == 48) && i + 1 < t->np && t->par[i + 1] == 2) i += 4;
            else sgr(t, p);
        }
        break;
    case 's': t->sx = t->cx; t->sy = t->cy; break;
    case 'u': t->cx = t->sx; t->cy = t->sy; break;
    case 'n':
        if (p0 == 6) { char b[24]; ksnprintf(b, sizeof b, "\x1b[%d;%dR", t->cy + 1, t->cx + 1); reply(t, b); }
        else if (p0 == 5) reply(t, "\x1b[0n");
        break;
    case 'c': if (!p0) reply(t, "\x1b[?6c"); break;
    }
    clamp(t);
}
static void put(term *t, int ch) {
    if (t->wrapnext) { t->cx = 0; newline(t); t->wrapnext = 0; }
    t->scr[t->cy * t->cols + t->cx] = attr_cell(t, ch);
    if (t->cx == t->cols - 1) t->wrapnext = 1;
    else t->cx++;
}
static void feed(term *t, uint8_t c) {
    if (t->st == 0) {
        if (t->u8left) {
            if ((c & 0xC0) == 0x80) {
                t->u8 = t->u8 << 6 | (c & 0x3F);
                if (--t->u8left == 0) put(t, t->u8 < 256 ? (int)t->u8 : '?');
                return;
            }
            t->u8left = 0;
            put(t, '?');
        }
        switch (c) {
        case 27: t->st = 1; return;
        case '\n': case 11: case 12: newline(t); t->wrapnext = 0; return;
        case '\r': t->cx = 0; t->wrapnext = 0; return;
        case '\b': if (t->cx) t->cx--; t->wrapnext = 0; return;
        case '\t': { int nx = (t->cx / 8 + 1) * 8; t->cx = nx < t->cols ? nx : t->cols - 1; return; }
        case 7: case 0: case 14: case 15: return;
        }
        if (c < 32 || c == 127) return;
        if (c >= 0xC0 && c < 0xF8) { t->u8 = c & (c >= 0xF0 ? 7 : c >= 0xE0 ? 15 : 31); t->u8left = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : 1; return; }
        if (c >= 0x80) { put(t, '?'); return; }
        put(t, c);
        return;
    }
    if (t->st == 1) {
        t->st = 0;
        switch (c) {
        case '[': t->st = 2; t->np = 0; t->priv = 0; memset(t->par, 0, sizeof t->par); return;
        case '(': case ')': case '#': t->st = 3; return;
        case ']': t->st = 4; t->title[0] = 0; return;
        case '7': t->sx = t->cx; t->sy = t->cy; return;
        case '8': t->cx = t->sx; t->cy = t->sy; return;
        case 'M': if (t->cy == t->top) scroll_down(t, t->top, t->bot, 1); else if (t->cy) t->cy--; return;
        case 'D': newline(t); return;
        case 'E': t->cx = 0; newline(t); return;
        case 'c': t->fg = 7; t->bg = 0; t->bold = t->rev = 0; t->top = 0; t->bot = t->rows - 1; erase(t, 0, t->cols * t->rows); t->cx = t->cy = 0; return;
        }
        return;
    }
    if (t->st == 3) { t->st = 0; return; }
    if (t->st == 4) {                           /* OSC: "0;title" BEL */
        if (c == 7 || c == 27) { t->st = c == 27 ? 1 : 0; return; }
        size_t l = strlen(t->title);
        if (l + 1 < sizeof t->title) { t->title[l] = (char)c; t->title[l + 1] = 0; }
        return;
    }
    if (c >= '0' && c <= '9') { if (!t->np) t->np = 1; t->par[t->np - 1] = t->par[t->np - 1] * 10 + (c - '0'); return; }
    if (c == ';') { if (!t->np) t->np = 1; if (t->np < 16) t->np++; return; }
    if (c == '?' || c == '>' || c == '=' || c == '!') { t->priv = (char)c; return; }
    if (c >= 0x40 && c <= 0x7e) { t->st = 0; csi(t, (char)c); return; }
}

static void set_winsize(term *t) {
    struct winsize ws = { (unsigned short)t->rows, (unsigned short)t->cols, (unsigned short)(t->cols * 8), (unsigned short)(t->rows * 16) };
    if (t->fd >= 0) ioctl(t->fd, TIOCSWINSZ, &ws);
}
static void term_resize(term *t, int cols, int rows) {
    if (cols < 10) cols = 10;
    if (rows < 3) rows = 3;
    if (cols > MAXCOLS) cols = MAXCOLS;
    if (rows > MAXROWS) rows = MAXROWS;
    if (cols == t->cols && rows == t->rows) return;
    alt_screen(t, 0);
    uint16_t *n = kmalloc((size_t)cols * rows * 2);
    if (!n) return;
    for (int i = 0; i < cols * rows; i++) n[i] = CELL(' ', 7, 0);
    /* keep the bottom of the old screen (where the cursor is), pushing what falls off into scrollback */
    int shift = t->cy - (rows - 1);
    if (shift < 0) shift = 0;
    for (int y = 0; y < shift && y < t->rows; y++) sb_push(t, t->scr + y * t->cols);
    for (int y = 0; y < rows && y + shift < t->rows; y++)
        memcpy(n + y * cols, t->scr + (y + shift) * t->cols, (size_t)(cols < t->cols ? cols : t->cols) * 2);
    kfree(t->scr);
    t->scr = n;
    t->cy -= shift;
    t->cols = cols; t->rows = rows;
    t->top = 0; t->bot = rows - 1;
    t->wrapnext = 0;
    clamp(t);
    set_winsize(t);
}

/* ---------- the window ---------- */
static void term_paint(win *w, const gctx *g, int cw, int ch) {
    term *t = w->st;
    g_fill(g, 0, 0, cw, ch, 0x0c0c0c);
    term_resize(t, (cw - 2 * TPAD) / 8, (ch - 2 * TPAD) / 16);
    int ox = TPAD, oy = TPAD;
    for (int y = 0; y < t->rows; y++) {
        const uint16_t *row;
        int sbline = y - t->view;                  /* < 0: from the scrollback */
        if (sbline < 0) {
            int idx = (t->sb_head + SB_LINES + sbline) % SB_LINES;
            row = t->sb + (size_t)idx * MAXCOLS;
        } else row = t->scr + sbline * t->cols;
        for (int x = 0; x < t->cols && x < MAXCOLS; x++) {
            uint16_t v = row[x];
            int c = v & 0xFF;
            uint32_t fg = console_rgb((v >> 8) & 15), bg = console_rgb((v >> 12) & 15);
            if (c == ' ' && !((v >> 12) & 15)) continue;
            g_mono(g, ox + x * 8, oy + y * 16, (unsigned char)c, fg, bg);
        }
    }
    if (t->view) {
        char b[48];
        ksnprintf(b, sizeof b, " scrollback -%d ", t->view);
        int tw = g_text_w(&font_ui_bold, b);
        g_rrect(g, cw - tw - 14, 6, tw + 8, 20, 5, 0xf29200);
        g_text(g, &font_ui_bold, cw - tw - 10, 8, b, 0xffffff);
    }
    int cy = t->cy + t->view;
    if (t->alive && t->cur_vis && cy < t->rows) {
        uint32_t cc = 0x39ff14;
        if (wm_focused() == w && (de_now() / 530) % 2 == 0) {
            uint16_t v = t->scr[t->cy * t->cols + t->cx];
            g_mono(g, ox + t->cx * 8, oy + cy * 16, (unsigned char)(v & 0xFF), 0x0c0c0c, cc);
        } else if (wm_focused() != w) g_rect_line(g, ox + t->cx * 8, oy + cy * 16, 8, 16, cc);
    }
    if (!t->alt) ui_scrollbar(g, cw - 12, 2, ch - 4, t->sb_n + t->rows, t->rows, t->sb_n - t->view);
}
static void term_send(term *t, const char *s, size_t n) {
    if (t->fd < 0 || !t->alive) return;
    while (n) {
        ssize_t r = write(t->fd, s, n);
        if (r <= 0) break;
        s += r; n -= (size_t)r;
    }
}
static void term_key(win *w, int k) {
    term *t = w->st;
    if (!t->alive) { if (t->hold) wm_close(w); return; }
    if (k == K_PGUP + 0x100) { t->view = t->view + t->rows / 2 > t->sb_n ? t->sb_n : t->view + t->rows / 2; return; }
    if (k == K_PGDN + 0x100) { t->view = t->view > t->rows / 2 ? t->view - t->rows / 2 : 0; return; }
    t->view = 0;
    const char *seq = 0;
    char c1[2];
    switch (k) {
    case K_UP: seq = t->app_cursor ? "\x1bOA" : "\x1b[A"; break;
    case K_DOWN: seq = t->app_cursor ? "\x1bOB" : "\x1b[B"; break;
    case K_RIGHT: seq = t->app_cursor ? "\x1bOC" : "\x1b[C"; break;
    case K_LEFT: seq = t->app_cursor ? "\x1bOD" : "\x1b[D"; break;
    case K_HOME: seq = "\x1b[1~"; break;
    case K_END: seq = "\x1b[4~"; break;
    case K_DEL: seq = "\x1b[3~"; break;
    case K_PGUP: seq = "\x1b[5~"; break;
    case K_PGDN: seq = "\x1b[6~"; break;
    case '\b': seq = "\x7f"; break;
    case '\n': seq = "\r"; break;
    default:
        if (k < 0 || k > 255) return;
        c1[0] = (char)k; c1[1] = 0;
        term_send(t, c1, 1);
        return;
    }
    term_send(t, seq, strlen(seq));
}
static void term_wheel(win *w, int dz) {
    term *t = w->st;
    t->view -= dz * 3;
    if (t->view < 0) t->view = 0;
    if (t->view > t->sb_n) t->view = t->sb_n;
}
static void term_closed(win *w) {
    term *t = w->st;
    if (t->alive && t->pid > 0) kill(-t->pid, SIGHUP), kill(t->pid, SIGHUP);
    if (t->fd >= 0) close(t->fd);
    kfree(t->scr); kfree(t->alt); kfree(t->sb);
}

static win *open_term(const char *title, char *const argv[], int hold, int cols, int rows) {
    int m = posix_openpt(O_RDWR | O_NOCTTY);
    if (m < 0 || grantpt(m) || unlockpt(m)) { if (m >= 0) close(m); msgbox("Terminal", "Can't open a pseudo-terminal (/dev/ptmx)."); return 0; }
    char *sn = ptsname(m);
    char slave[64];
    kstrlcpy(slave, sn ? sn : "", sizeof slave);
    win *w = wm_open(title, IC_TERM, cols * 8 + 2 * TPAD, rows * 16 + 2 * TPAD);
    if (!w) { close(m); return 0; }
    term *t = kcalloc(sizeof *t);
    if (t) { t->scr = kmalloc((size_t)cols * rows * 2); t->sb = kmalloc((size_t)SB_LINES * MAXCOLS * 2); }
    if (!t || !t->scr || !t->sb) { if (t) { kfree(t->scr); kfree(t->sb); kfree(t); } close(m); wm_close(w); return 0; }
    w->st = t;
    t->fd = m; t->hold = hold;
    t->cols = cols; t->rows = rows; t->bot = rows - 1;
    t->fg = 7; t->cur_vis = 1;
    for (int i = 0; i < cols * rows; i++) t->scr[i] = CELL(' ', 7, 0);
    kstrlcpy(t->title, title, sizeof t->title);
    w->paint = term_paint; w->key = term_key; w->wheel = term_wheel; w->closed = term_closed;
    w->minw = 260; w->minh = 140;
    set_winsize(t);
    pid_t pid = fork();
    if (pid == 0) {
        setsid();
        int s = open(slave, O_RDWR);
        if (s < 0) _exit(127);
        ioctl(s, TIOCSCTTY, 0);
        struct termios tio;
        if (!tcgetattr(s, &tio)) {
            tio.c_cc[VERASE] = 127;
            tio.c_iflag |= ICRNL | IUTF8;
            tio.c_oflag |= OPOST | ONLCR;
            tio.c_lflag |= ICANON | ECHO | ECHOE | ISIG | IEXTEN;
            tcsetattr(s, TCSANOW, &tio);
        }
        dup2(s, 0); dup2(s, 1); dup2(s, 2);
        if (s > 2) close(s);
        for (int fd = 3; fd < 256; fd++) close(fd);
        signal(SIGPIPE, SIG_DFL); signal(SIGCHLD, SIG_DFL);
        setenv("TERM", "linux", 1);
        setenv("SLOPDE", de_solo ? "app" : "1", 1);
        unsetenv("COLUMNS"); unsetenv("LINES");
        execv(argv[0], argv);
        dprintf(2, "can't run %s\n", argv[0]);
        _exit(127);
    }
    if (pid < 0) { msgbox("Terminal", "Can't start the program (fork failed)."); wm_close(w); return 0; }
    t->pid = pid; t->alive = 1;
    fcntl(m, F_SETFL, O_NONBLOCK);
    fcntl(m, F_SETFD, FD_CLOEXEC);
    return w;
}

/* public: the Terminal app, BusyBox sh, and "run this command for me" */
win *app_terminal(void) {
    if (solo_spawn("terminal", 0)) return 0;
    char *argv[] = { (char *)p_self, 0 };
    return open_term("Terminal - slopsh", argv, 0, 90, 28);
}
win *app_linux_shell(void) {
    if (solo_spawn("shell", 0)) return 0;
    if (slop_hosted) {                     /* on your own distro: your own shell */
        const char *sh = getenv("SHELL");
        if (!sh || !*sh || !strcmp(sh, p_self)) sh = "/bin/bash";
        if (access(sh, X_OK)) sh = "/bin/sh";
        const char *b = strrchr(sh, '/');
        char title[64];
        ksnprintf(title, sizeof title, "Linux Shell - %s", b ? b + 1 : sh);
        char *av[] = { (char *)sh, "-l", 0 };
        return open_term(title, av, 0, 90, 28);
    }
    static char *argv[] = { "/bin/sh", "-l", 0 };
    return open_term("Linux Shell - sh", argv, 0, 90, 28);
}
win *term_run(const char *title, const char *cmdline) {
    if (solo_spawn("run", cmdline)) return 0;
    char *argv[] = { (char *)p_self, "-c", (char *)cmdline, 0 };
    return open_term(title, argv, 1, 90, 26);
}
void term_inject(const char *cmd) {
    char title[64];
    ksnprintf(title, sizeof title, "Terminal - %s", cmd);
    term_run(title, cmd);
}

/* the event loop's side of things */
int term_fd(win *w) { return w->paint == term_paint ? ((term *)w->st)->fd : -1; }
int term_is(win *w) { return w->paint == term_paint; }
/* read whatever the program wrote; 1 if anything changed */
int term_io(win *w) {
    term *t = w->st;
    if (t->fd < 0) return 0;
    uint8_t buf[4096];
    int changed = 0;
    for (int i = 0; i < 16; i++) {
        ssize_t n = read(t->fd, buf, sizeof buf);
        if (n <= 0) {
            if (n < 0 && (errno == EAGAIN || errno == EINTR)) break;
            /* EIO: the program (and everyone holding the tty) is gone */
            close(t->fd); t->fd = -1;
            break;
        }
        for (ssize_t k = 0; k < n; k++) feed(t, buf[k]);
        changed = 1;
    }
    return changed;
}
/* a child exited (from waitpid in the event loop) */
int term_reaped(win *w, int pid, int status) {
    term *t = w->st;
    if (t->pid != pid) return 0;
    term_io(w);
    t->alive = 0;
    t->status = status;
    if (!t->hold) { wm_close(w); return 1; }
    const char *msg = WIFEXITED(status) && WEXITSTATUS(status) == 0 ? "\r\n\x1b[1;32m[done]\x1b[0m press any key to close this window"
                                                                    : "\r\n\x1b[1;31m[failed]\x1b[0m press any key to close this window";
    for (const char *s = msg; *s; s++) feed(t, (uint8_t)*s);
    ksnprintf(w->title, sizeof w->title, "%s (finished)", t->title);
    return 1;
}
