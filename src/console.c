/* SlopOS console, Linux edition: the shell's terminal is a real tty.
 * Output is buffered and coloured with ANSI escapes; input is read in raw
 * mode and turned into keys (arrows, Home/End, Del, Ctrl-C) for the line
 * editor and SlopScript programs. */
#include "console.h"
#include "lib.h"
#include "timer.h"
#include <unistd.h>
#include <termios.h>
#include <poll.h>
#include <signal.h>
#include <sys/ioctl.h>
#include <stdlib.h>

int con_w = 80, con_h = 24;
uint16_t con_cells[CON_MAXW * CON_MAXH];
int con_cx, con_cy;
static uint8_t color = 0x07;
static int tty_ok, raw_on, eof;
static struct termios orig;

static const uint32_t palette[16] = {
    0x0c0c0c, 0x0037da, 0x13a10e, 0x3a96dd, 0xc50f1f, 0x881798, 0xc19c00, 0xcccccc,
    0x767676, 0x3b78ff, 0x16c60c, 0x61d6d6, 0xe74856, 0xb4009e, 0xf9f1a5, 0xf2f2f2,
};
uint32_t console_rgb(int i) { return palette[i & 15]; }

/* ---------- output ---------- */
static char obuf[8192];
static size_t olen;
void console_flush(void) {
    size_t o = 0;
    while (o < olen) {
        ssize_t w = write(1, obuf + o, olen - o);
        if (w <= 0) break;
        o += (size_t)w;
    }
    olen = 0;
}
void kputc(char c) {
    if (olen == sizeof obuf) console_flush();
    obuf[olen++] = c;
}
void kputs(const char *s) { while (*s) kputc(*s++); }
static void kout(char c, void *ctx) { (void)ctx; kputc(c); }
void kprintf(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    kvformat(kout, 0, fmt, ap);
    va_end(ap);
}
void serial_write(const char *s) { kputs(s); }

/* VGA attribute byte (what all the slop code speaks) -> ANSI SGR */
static const uint8_t vga2ansi[8] = { 0, 4, 2, 6, 1, 5, 3, 7 };
void console_set_color(uint8_t c) {
    if (!c) c = 0x07;
    if (c == color) return;
    color = c;
    if (!tty_ok) return;
    int fg = c & 15, bg = c >> 4;
    char b[32];
    if (c == 0x07) { kputs("\x1b[0m"); return; }
    int n = ksnprintf(b, sizeof b, "\x1b[0;%dm", fg == 7 ? 39 : (fg & 8 ? 90 : 30) + vga2ansi[fg & 7]);
    if (bg) ksnprintf(b + n - 1, sizeof b - (size_t)n + 1, ";%dm", (bg & 8 ? 100 : 40) + vga2ansi[bg & 7]);
    kputs(b);
}
uint8_t console_get_color(void) { return color; }
void console_clear(void) { if (tty_ok) kputs("\x1b[H\x1b[2J"); }
void console_goto(int x, int y) {
    if (x < 0) x = 0;
    if (y < 0) y = 0;
    con_cx = x; con_cy = y;
    kprintf("\x1b[%d;%dH", y + 1, x + 1);
}
int console_mode(void) { return CON_TERM; }
void console_set_mode(int m, int w, int h) { (void)m; (void)w; (void)h; }

static void winch(int sig) {
    (void)sig;
    struct winsize ws;
    if (!ioctl(0, TIOCGWINSZ, &ws) && ws.ws_col && ws.ws_row) {
        con_w = ws.ws_col > CON_MAXW ? CON_MAXW : ws.ws_col;
        con_h = ws.ws_row > CON_MAXH ? CON_MAXH : ws.ws_row;
    }
}
int console_is_tty(void) { return tty_ok; }
void console_raw(int on) {
    if (!tty_ok || on == raw_on) return;
    console_flush();
    if (on) {
        struct termios t = orig;
        t.c_lflag &= ~(tcflag_t)(ICANON | ECHO | ISIG | IEXTEN);
        t.c_iflag &= ~(tcflag_t)(IXON | ICRNL | INLCR | IGNCR);
        t.c_oflag |= OPOST | ONLCR;
        t.c_cc[VMIN] = 1; t.c_cc[VTIME] = 0;
        tcsetattr(0, TCSANOW, &t);
    } else tcsetattr(0, TCSANOW, &orig);
    raw_on = on;
}
static void restore(void) { console_set_color(0x07); console_raw(0); console_flush(); }
void console_init(void) {
    tty_ok = isatty(0) && tcgetattr(0, &orig) == 0;
    if (tty_ok) {
        /* a sane cooked mode for the programs we start (serial lines come up odd) */
        orig.c_iflag |= ICRNL; orig.c_iflag &= ~(tcflag_t)(INLCR | IGNCR);
        orig.c_oflag |= OPOST | ONLCR;
        orig.c_lflag |= ICANON | ECHO | ECHOE | ISIG | IEXTEN;
        orig.c_cc[VERASE] = 127; orig.c_cc[VINTR] = 3;
        tcsetattr(0, TCSANOW, &orig);
        signal(SIGWINCH, winch);
        winch(0);
        console_raw(1);
    }
    atexit(restore);
}

/* ---------- input ---------- */
static uint8_t ibuf[512];
static unsigned ih, it;
static int brk_flag;
void console_push(int c) {
    if (c == 3) { brk_flag = 1; ih = it = 0; return; }
    if (((ih + 1) & 511) != it) { ibuf[ih] = (uint8_t)c; ih = (ih + 1) & 511; }
}
void mouse_init(void) {}

static int esc_state, esc_num, last_cr;
static void in_byte(int c) {
    if (esc_state == 1) {
        if (c == '[' || c == 'O') { esc_state = 2; esc_num = 0; return; }
        esc_state = 0; console_push(27);
    } else if (esc_state == 2) {
        if (c >= '0' && c <= '9') { esc_num = esc_num * 10 + (c - '0'); return; }
        if (c == ';') return;
        esc_state = 0;
        switch (c) {
        case 'A': console_push(K_UP); return;    case 'B': console_push(K_DOWN); return;
        case 'C': console_push(K_RIGHT); return; case 'D': console_push(K_LEFT); return;
        case 'H': console_push(K_HOME); return;  case 'F': console_push(K_END); return;
        case '~':
            switch (esc_num) {
            case 1: case 7: console_push(K_HOME); return;
            case 4: case 8: console_push(K_END); return;
            case 3: console_push(K_DEL); return;
            case 5: console_push(K_PGUP); return;
            case 6: console_push(K_PGDN); return;
            }
            return;
        }
        return;
    }
    if (c == 27) { esc_state = 1; return; }
    if (c == '\n' && last_cr) { last_cr = 0; return; }   /* CR LF from a serial line: one Enter */
    last_cr = c == '\r';
    if (c == '\r') c = '\n';
    if (c == 127 || c == 8) c = '\b';
    console_push(c);
}
static void read_input(int wait_ms) {
    if (eof) return;
    struct pollfd p = { 0, POLLIN, 0 };
    int first = 1;
    for (;;) {
        console_flush();
        if (poll(&p, 1, first ? wait_ms : 0) <= 0) break;
        first = 0;
        uint8_t b[256];
        ssize_t n = read(0, b, sizeof b);
        if (n <= 0) { eof = 1; break; }
        for (ssize_t i = 0; i < n; i++) in_byte(b[i]);
        if (esc_state == 1 && poll(&p, 1, 30) <= 0) { esc_state = 0; console_push(27); }   /* a lone Esc */
    }
}
void console_poll(void) { read_input(0); }
void console_wait(int ms) { if (it == ih && !brk_flag) read_input(ms); }
int console_eof(void) { return eof && it == ih; }
int console_trygetc(void) {
    console_poll();
    if (it == ih) return -1;
    int c = ibuf[it];
    it = (it + 1) & 511;
    return c;
}
char console_getc(void) {
    int c;
    while ((c = console_trygetc()) < 0) {
        if (eof) return 4;
        console_wait(-1);
    }
    return (char)c;
}
int console_break(void) {
    console_poll();
    if (brk_flag) { brk_flag = 0; return 1; }
    return 0;
}

/* not a terminal (a script piped in): plain lines, no echo */
static int plain_readline(char *buf, size_t max) {
    size_t len = 0;
    for (;;) {
        int c = console_trygetc();
        if (c < 0) {
            if (eof) { buf[len] = 0; return len ? (int)len : -2; }
            console_wait(-1);
            continue;
        }
        if (c == '\n') { buf[len] = 0; return (int)len; }
        if (c >= 32 && c < 127 && len + 1 < max) buf[len++] = (char)c;
    }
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
    brk_flag = 0;
    if (!tty_ok) return plain_readline(buf, max);
    for (;;) {
        int c = console_trygetc();
        if (brk_flag) { brk_flag = 0; kputs("^C\n"); buf[0] = 0; return -1; }
        if (c < 0) {
            if (eof) { if (len) { buf[len] = 0; kputc('\n'); return len; } return -2; }
            console_wait(-1);
            continue;
        }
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
        if (c == 4 && !len) { kputc('\n'); return -2; }      /* Ctrl-D on an empty line: EOF */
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
