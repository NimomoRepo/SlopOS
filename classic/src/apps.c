/* SlopDE apps: Terminal, My Slop, SlopPad, Slop Store, SlopPaint,
 * Slopsweeper and About. */
#include "de_internal.h"
#include "console.h"
#include "lib.h"
#include "timer.h"
#include "spm.h"
#include "shell.h"

int de_blink(void);

/* ================= Terminal ================= */
#define TPAD 8
static void term_paint(win *w, const gctx *g, int cw, int ch) {
    g_fill(g, 0, 0, cw, ch, 0x0c0c0c);
    int ox = (cw - con_w * 8) / 2, oy = (ch - con_h * 16) / 2;
    if (ox < 0) ox = 0;
    if (oy < 0) oy = 0;
    for (int y = 0; y < con_h; y++)
        for (int x = 0; x < con_w; x++) {
            uint16_t v = con_cells[y * con_w + x];
            uint32_t bg = console_rgb((v >> 12) & 15);
            g_mono(g, ox + x * 8, oy + y * 16, (unsigned char)(v & 0xFF), console_rgb((v >> 8) & 15), bg);
        }
    if (wm_focused() == w && de_blink()) {
        uint16_t v = con_cells[con_cy * con_w + con_cx];
        g_mono(g, ox + con_cx * 8, oy + con_cy * 16, (unsigned char)(v & 0xFF), 0x0c0c0c, console_rgb(console_get_color() & 15));
    } else if (wm_focused() != w) {
        g_rect_line(g, ox + con_cx * 8, oy + con_cy * 16, 8, 16, console_rgb(console_get_color() & 15));
    }
}
win *app_terminal(void) {
    win *w = wm_open("Terminal - slopsh", IC_TERM, con_w * 8 + 2 * TPAD, con_h * 16 + 2 * TPAD);
    if (!w) return 0;
    w->resizable = 0;
    w->paint = term_paint;
    w->x = scr_w > w->w + 140 ? 130 : 0;
    w->y = 40;
    if (w->y + w->h > scr_h - TASKBAR_H) w->y = 0;
    return w;
}

/* ================= My Slop (files) ================= */
#define F_ROW 26
#define F_TOP 46
typedef struct { char path[FS_PATH]; int scroll, sel, last_idx; uint32_t last_t; } files_st;
static fs_node *f_items[FS_MAX];
static int files_count(files_st *s) { return fs_list(s->path, f_items, FS_MAX); }
static int ends_with(const char *s, const char *suf) {
    size_t a = strlen(s), b = strlen(suf);
    return a >= b && !strcmp(s + a - b, suf);
}
static int file_icon(fs_node *n) {
    if (n->dir) return IC_FOLDER;
    if (ends_with(n->path, ".slop")) return IC_SLOP;
    if (!strncmp(n->path, "/bin/", 5)) return IC_PROG;
    if (ends_with(n->path, "SLOPBUILD")) return IC_PKG;
    return IC_DOC;
}
static void files_title(win *w, files_st *s) { ksnprintf(w->title, sizeof w->title, "My Slop - %s", s->path); }
static void files_go(win *w, files_st *s, const char *p) {
    char abs[FS_PATH];
    if (fs_resolve(p, abs)) return;
    fs_node *n = fs_lookup(abs);
    if (!n || !n->dir) return;
    kstrlcpy(s->path, abs, FS_PATH);
    s->scroll = 0; s->sel = -1;
    files_title(w, s);
}
static void files_open(win *w, files_st *s, fs_node *n) {
    if (n->dir) { files_go(w, s, n->path); return; }
    char cmd[FS_PATH + 8];
    if (ends_with(n->path, ".slop")) { ksnprintf(cmd, sizeof cmd, "run %s", n->path); term_inject(cmd); }
    else if (!strncmp(n->path, "/bin/", 5)) term_inject(fs_basename(n->path));
    else app_pad(n->path);
}
static void files_paint(win *w, const gctx *g, int cw, int ch) {
    files_st *s = w->st;
    g_vgrad(g, 0, 0, cw, 40, 0xffffff, 0xeef2f7);
    g_fill(g, 0, 40, cw, 1, 0xd5dbe3);
    ui_button(g, 8, 7, 62, 26, "Up", BTN_NORMAL, in_rect(w->mx, w->my, 8, 7, 62, 26));
    ui_button(g, 76, 7, 70, 26, "Home", BTN_NORMAL, in_rect(w->mx, w->my, 76, 7, 70, 26));
    ui_field(g, 154, 7, cw - 162, 26, s->path, 0);
    int n = files_count(s);
    int view = ch - F_TOP - 26;
    int content = n * F_ROW;
    if (s->scroll > content - view) s->scroll = content - view;
    if (s->scroll < 0) s->scroll = 0;
    gctx lg = g_sub(g, 0, F_TOP, cw, view);
    g_fill(&lg, 0, 0, cw, view, 0xffffff);
    for (int i = 0; i < n; i++) {
        int y = i * F_ROW - s->scroll;
        if (y + F_ROW < 0 || y > view) continue;
        int hov = in_rect(w->mx, w->my, 0, F_TOP + y, cw - 14, F_ROW) && w->my >= F_TOP && w->my < F_TOP + view;
        if (i == s->sel) g_rrect(&lg, 4, y + 1, cw - 22, F_ROW - 2, 4, 0xcce4ff);
        else if (hov) g_rrect(&lg, 4, y + 1, cw - 22, F_ROW - 2, 4, 0xeaf3ff);
        draw_icon(&lg, file_icon(f_items[i]), 12, y + 4, 18);
        g_text_fit(&lg, &font_ui, 38, y + 6, cw - 180, fs_basename(f_items[i]->path), 0x1d2733);
        char info[32];
        if (f_items[i]->dir) kstrlcpy(info, "folder", sizeof info);
        else if (ends_with(f_items[i]->path, ".slop")) ksnprintf(info, sizeof info, "SlopScript, %u B", (uint32_t)f_items[i]->size);
        else ksnprintf(info, sizeof info, "%u bytes", (uint32_t)f_items[i]->size);
        g_text(&lg, &font_ui, cw - 130, y + 6, info, 0x7b8794);
    }
    if (!n) g_text_center(&lg, &font_ui, 0, 30, cw, "This folder is empty. Pure, unslopped emptiness.", 0x7b8794);
    ui_scrollbar(g, cw - 13, F_TOP + 2, view - 4, content, view, s->scroll);
    g_fill(g, 0, ch - 26, cw, 26, 0xeef2f7);
    g_fill(g, 0, ch - 26, cw, 1, 0xd5dbe3);
    char st[96];
    ksnprintf(st, sizeof st, "%d items    double-click to open, .slop files run in the terminal", n);
    g_text(g, &font_ui, 10, ch - 20, st, 0x5b6673);
}
static void files_mouse(win *w, int x, int y, int btn, int down) {
    files_st *s = w->st;
    if (down != 1 || btn != 1) return;
    int cw, ch;
    wm_client_size(w, &cw, &ch);
    if (in_rect(x, y, 8, 7, 62, 26)) { char up[FS_PATH]; fs_parent(s->path, up); files_go(w, s, up); return; }
    if (in_rect(x, y, 76, 7, 70, 26)) { files_go(w, s, "/home"); return; }
    int view = ch - F_TOP - 26, n = files_count(s);
    if (x >= cw - 14 && y >= F_TOP && y < F_TOP + view) { s->scroll = ui_scrollbar_click(y, F_TOP + 2, view - 4, n * F_ROW, view, s->scroll); return; }
    if (y < F_TOP || y >= F_TOP + view) return;
    int i = (y - F_TOP + s->scroll) / F_ROW;
    if (i >= n) { s->sel = -1; return; }
    uint32_t now = de_now();
    if (i == s->last_idx && now - s->last_t < 450) { s->last_t = 0; files_open(w, s, f_items[i]); return; }
    s->sel = i; s->last_idx = i; s->last_t = now;
}
static void files_key(win *w, int k) {
    files_st *s = w->st;
    int n = files_count(s);
    if (k == K_DOWN && s->sel + 1 < n) s->sel++;
    else if (k == K_UP && s->sel > 0) s->sel--;
    else if (k == '\n' && s->sel >= 0 && s->sel < n) { files_open(w, s, f_items[s->sel]); return; }
    else if (k == '\b') { char up[FS_PATH]; fs_parent(s->path, up); files_go(w, s, up); return; }
    else return;
    int cw, ch;
    wm_client_size(w, &cw, &ch);
    int view = ch - F_TOP - 26;
    if (s->sel * F_ROW < s->scroll) s->scroll = s->sel * F_ROW;
    if ((s->sel + 1) * F_ROW > s->scroll + view) s->scroll = (s->sel + 1) * F_ROW - view;
}
static void files_wheel(win *w, int dz) { files_st *s = w->st; s->scroll += dz * F_ROW * 3; }
void app_files(const char *path) {
    win *w = wm_open("My Slop", IC_FILES, 560, 420);
    if (!w) return;
    files_st *s = kcalloc(sizeof *s);
    if (!s) { wm_close(w); return; }
    w->st = s;
    s->sel = -1; s->last_idx = -1;
    kstrlcpy(s->path, "/", FS_PATH);
    files_go(w, s, path);
    w->paint = files_paint; w->mouse = files_mouse; w->key = files_key; w->wheel = files_wheel;
    w->minw = 360; w->minh = 220;
}

/* ================= SlopPad ================= */
#define PAD_CAP 65536
#define PAD_TOOL 42
#define PAD_GUT 44
typedef struct { char path[FS_PATH]; char *buf; int len, cur, top, modified, field; char status[96]; } pad_st;
static int pad_line_start(pad_st *p, int pos) { while (pos > 0 && p->buf[pos - 1] != '\n') pos--; return pos; }
static int pad_line_of(pad_st *p, int pos) { int l = 0; for (int i = 0; i < pos; i++) l += p->buf[i] == '\n'; return l; }
static int pad_pos_of_line(pad_st *p, int line) {
    int i = 0;
    while (line > 0 && i < p->len) { if (p->buf[i] == '\n') line--; i++; }
    return i;
}
static void pad_title(win *w, pad_st *p) {
    ksnprintf(w->title, sizeof w->title, "%s%s - SlopPad", p->modified ? "*" : "", p->path[0] ? fs_basename(p->path) : "untitled");
}
static void pad_load(win *w, pad_st *p, const char *path) {
    char abs[FS_PATH];
    if (fs_resolve(path, abs)) return;
    kstrlcpy(p->path, abs, FS_PATH);
    fs_node *n = fs_lookup(abs);
    p->len = 0; p->cur = 0; p->top = 0; p->modified = 0;
    if (n && !n->dir) {
        p->len = (int)(n->size < PAD_CAP - 1 ? n->size : PAD_CAP - 1);
        memcpy(p->buf, n->data, (size_t)p->len);
        ksnprintf(p->status, sizeof p->status, "opened %s", abs);
    } else ksnprintf(p->status, sizeof p->status, "new file: %s", abs);
    pad_title(w, p);
}
static void pad_save(win *w, pad_st *p) {
    if (!p->path[0]) { p->field = 1; kstrlcpy(p->status, "type a file name in the path box, then save", sizeof p->status); return; }
    if (fs_write(p->path, p->buf, (size_t)p->len)) {
        p->modified = 0;
        ksnprintf(p->status, sizeof p->status, "saved %s (%d bytes). zero mistakes.", p->path, p->len);
    } else ksnprintf(p->status, sizeof p->status, "can't save %s: does the folder exist?", p->path);
    pad_title(w, p);
}
static int pad_rows(win *w) { int cw, ch; wm_client_size(w, &cw, &ch); return (ch - PAD_TOOL - 26 - 8) / 16; }
static void pad_scroll_to_cursor(win *w, pad_st *p) {
    int line = pad_line_of(p, p->cur), rows = pad_rows(w);
    if (line < p->top) p->top = line;
    if (line >= p->top + rows) p->top = line - rows + 1;
}
static void pad_paint(win *w, const gctx *g, int cw, int ch) {
    pad_st *p = w->st;
    g_vgrad(g, 0, 0, cw, PAD_TOOL - 2, 0xffffff, 0xeef2f7);
    g_fill(g, 0, PAD_TOOL - 2, cw, 1, 0xd5dbe3);
    const char *btn[] = { "New", "Open", "Save" };
    for (int i = 0; i < 3; i++) ui_button(g, 8 + i * 66, 7, 60, 26, btn[i], i == 2 ? BTN_BLUE : BTN_NORMAL, in_rect(w->mx, w->my, 8 + i * 66, 7, 60, 26));
    ui_field(g, 214, 7, cw - 222, 26, p->path, p->field == 1 && wm_focused() == w);
    int ty = PAD_TOOL, th = ch - PAD_TOOL - 26;
    g_fill(g, 0, ty, cw, th, 0xffffff);
    g_fill(g, 0, ty, PAD_GUT, th, 0xf0f3f7);
    g_fill(g, PAD_GUT, ty, 1, th, 0xdde3ea);
    gctx tg = g_sub(g, 0, ty + 4, cw, th - 4);
    int rows = pad_rows(w), line = 0, i = 0;
    while (line < p->top && i < p->len) { if (p->buf[i] == '\n') line++; i++; }
    int curline = pad_line_of(p, p->cur);
    for (int r = 0; r < rows && line <= pad_line_of(p, p->len); r++, line++) {
        char num[8];
        ksnprintf(num, sizeof num, "%4d", line + 1);
        if (line == curline) g_fill(&tg, PAD_GUT + 1, r * 16, cw, 16, 0xf3f8ff);
        for (int k = 0; num[k]; k++) g_mono(&tg, 4 + k * 8, r * 16, (unsigned char)num[k], line == curline ? 0x1a64dc : 0x9aa5b4, line == curline ? 0xf3f8ff : 0xf0f3f7);
        int col = 0;
        int start = i;
        while (i < p->len && p->buf[i] != '\n') {
            int x = PAD_GUT + 8 + col * 8;
            if (x + 8 < cw) {
                unsigned char c = (unsigned char)p->buf[i];
                uint32_t fg = 0x1d2733;
                if (c == '#') { /* comment to end of line */
                    int j = i;
                    while (j < p->len && p->buf[j] != '\n') {
                        int xx = PAD_GUT + 8 + (col + j - i) * 8;
                        if (xx + 8 < cw) g_mono(&tg, xx, r * 16, (unsigned char)p->buf[j], 0x6a9955, line == curline ? 0xf3f8ff : 0xffffff);
                        j++;
                    }
                    col += j - i; i = j;
                    break;
                }
                if (c == '"') fg = 0xa31515;
                g_mono(&tg, x, r * 16, c == '\t' ? ' ' : c, fg, line == curline ? 0xf3f8ff : 0xffffff);
            }
            i++; col++;
        }
        if (line == curline && wm_focused() == w && p->field == 0) {
            int ccol = p->cur - start;
            if ((de_now() / 500) % 2 == 0) g_fill(&tg, PAD_GUT + 8 + ccol * 8, r * 16, 2, 16, 0x1a64dc);
        }
        if (i < p->len && p->buf[i] == '\n') i++;
        else if (i >= p->len) { line++; break; }
    }
    g_fill(g, 0, ch - 26, cw, 26, 0xeef2f7);
    g_fill(g, 0, ch - 26, cw, 1, 0xd5dbe3);
    char st[160];
    ksnprintf(st, sizeof st, "Ln %d, Col %d    %s", curline + 1, p->cur - pad_line_start(p, p->cur) + 1, p->status);
    g_text_fit(g, &font_ui, 10, ch - 20, cw - 120, st, 0x5b6673);
    g_text(g, &font_ui_bold, cw - 104, ch - 20, "Ctrl+S saves", 0x5b6673);
}
static void pad_insert(pad_st *p, char c) {
    if (p->len >= PAD_CAP - 1) return;
    memmove(p->buf + p->cur + 1, p->buf + p->cur, (size_t)(p->len - p->cur));
    p->buf[p->cur++] = c;
    p->len++;
    p->modified = 1;
}
static void pad_key(win *w, int k) {
    pad_st *p = w->st;
    if (k == 19) { pad_save(w, p); return; }          /* Ctrl-S */
    if (p->field == 1) {
        size_t l = strlen(p->path);
        if (k == '\n') { p->field = 0; pad_title(w, p); kstrlcpy(p->status, "path set. Save writes here, Open loads it.", sizeof p->status); }
        else if (k == '\b') { if (l) p->path[l - 1] = 0; }
        else if (k == 27) p->field = 0;
        else if (k >= 32 && k < 127 && l + 1 < FS_PATH) { p->path[l] = (char)k; p->path[l + 1] = 0; }
        return;
    }
    int ls = pad_line_start(p, p->cur), col = p->cur - ls;
    if (k == K_LEFT) { if (p->cur) p->cur--; }
    else if (k == K_RIGHT) { if (p->cur < p->len) p->cur++; }
    else if (k == K_HOME) p->cur = ls;
    else if (k == K_END) { while (p->cur < p->len && p->buf[p->cur] != '\n') p->cur++; }
    else if (k == K_UP || k == K_DOWN || k == K_PGUP || k == K_PGDN) {
        int line = pad_line_of(p, p->cur), total = pad_line_of(p, p->len);
        int d = k == K_UP ? -1 : k == K_DOWN ? 1 : k == K_PGUP ? -pad_rows(w) : pad_rows(w);
        line += d;
        if (line < 0) line = 0;
        if (line > total) line = total;
        int s = pad_pos_of_line(p, line), e = s;
        while (e < p->len && p->buf[e] != '\n') e++;
        p->cur = s + (col < e - s ? col : e - s);
    }
    else if (k == '\b') { if (p->cur) { memmove(p->buf + p->cur - 1, p->buf + p->cur, (size_t)(p->len - p->cur)); p->cur--; p->len--; p->modified = 1; } }
    else if (k == K_DEL) { if (p->cur < p->len) { memmove(p->buf + p->cur, p->buf + p->cur + 1, (size_t)(p->len - p->cur - 1)); p->len--; p->modified = 1; } }
    else if (k == '\n') {
        int ind = 0;
        while (ls + ind < p->len && p->buf[ls + ind] == ' ') ind++;   /* keep indentation */
        pad_insert(p, '\n');
        for (int i = 0; i < ind; i++) pad_insert(p, ' ');
    }
    else if (k == '\t') { for (int i = 0; i < 4; i++) pad_insert(p, ' '); }
    else if (k >= 32 && k < 127) pad_insert(p, (char)k);
    pad_scroll_to_cursor(w, p);
    pad_title(w, p);
}
static void pad_mouse(win *w, int x, int y, int btn, int down) {
    pad_st *p = w->st;
    if (btn != 1 || down == 0) return;
    int cw, ch;
    wm_client_size(w, &cw, &ch);
    if (down == 1 && y < PAD_TOOL) {
        if (in_rect(x, y, 8, 7, 60, 26)) { p->path[0] = 0; p->len = p->cur = p->top = 0; p->modified = 0; kstrlcpy(p->status, "new file", sizeof p->status); pad_title(w, p); }
        else if (in_rect(x, y, 74, 7, 60, 26)) { if (p->path[0]) pad_load(w, p, p->path); else { p->field = 1; kstrlcpy(p->status, "type a path to open, then click Open", sizeof p->status); } }
        else if (in_rect(x, y, 140, 7, 60, 26)) pad_save(w, p);
        else if (x >= 214) p->field = 1;
        return;
    }
    if (y < PAD_TOOL || y >= ch - 26) return;
    p->field = 0;
    int line = p->top + (y - PAD_TOOL - 4) / 16, col = (x - PAD_GUT - 8 + 4) / 8;
    if (col < 0) col = 0;
    int total = pad_line_of(p, p->len);
    if (line > total) line = total;
    int s = pad_pos_of_line(p, line), e = s;
    while (e < p->len && p->buf[e] != '\n') e++;
    p->cur = s + (col < e - s ? col : e - s);
}
static void pad_wheel(win *w, int dz) {
    pad_st *p = w->st;
    p->top += dz * 3;
    int total = pad_line_of(p, p->len);
    if (p->top > total) p->top = total;
    if (p->top < 0) p->top = 0;
}
static void pad_closed(win *w) { pad_st *p = w->st; kfree(p->buf); }
void app_pad(const char *path) {
    win *w = wm_open("SlopPad", IC_PAD, 640, 460);
    if (!w) return;
    pad_st *p = kcalloc(sizeof *p);
    char *buf = p ? kmalloc(PAD_CAP) : 0;
    if (!buf) { kfree(p); wm_close(w); return; }
    p->buf = buf;
    w->st = p;
    w->paint = pad_paint; w->key = pad_key; w->mouse = pad_mouse; w->wheel = pad_wheel; w->closed = pad_closed;
    w->minw = 420; w->minh = 220;
    if (path) pad_load(w, p, path);
    else { kstrlcpy(p->status, "welcome to SlopPad. type something sloppy.", sizeof p->status); pad_title(w, p); }
}

/* ================= Slop Store ================= */
#define ST_HEAD 84
#define CARD_H 104
static spm_pkg st_pkgs[64];
typedef struct { int scroll; } store_st;
static uint32_t pkg_color(const char *n) {
    static const uint32_t cols[] = { 0x2f7ff5, 0x2ea44f, 0xf06a00, 0xb4009e, 0xe0442c, 0x0e9aa7, 0x7a5af8, 0xd4a300 };
    uint32_t h = 7;
    while (*n) h = h * 31 + (uint8_t)*n++;
    return cols[h % 8];
}
static void card_rect(int i, int cw, int *x, int *y, int *w) {
    int colw = (cw - 14 - 3 * 12) / 2;
    *x = 12 + (i % 2) * (colw + 12);
    *y = ST_HEAD + 12 + (i / 2) * (CARD_H + 12);
    *w = colw;
}
static void store_buttons(spm_pkg *p, int x, int y, int w, int *bx, int *bw, int *n, const char **lab, int *sty, char cmd[][64]) {
    *n = 0;
    int right = x + w - 12;
    if (!p->installed) {
        lab[0] = "Get"; sty[0] = BTN_GREEN; bw[0] = 70; ksnprintf(cmd[0], 64, "spm install %s", p->name); *n = 1;
    } else {
        lab[0] = "Remove"; sty[0] = BTN_NORMAL; bw[0] = 80; ksnprintf(cmd[0], 64, "spm remove %s", p->name); *n = 1;
        if (!strcmp(p->type, "bin")) { lab[1] = "Run"; sty[1] = BTN_BLUE; bw[1] = 64; ksnprintf(cmd[1], 64, "%s", p->name); *n = 2; }
    }
    for (int i = 0; i < *n; i++) { right -= bw[i]; bx[i] = right; right -= 8; }
    (void)y;
}
static void store_paint(win *w, const gctx *g, int cw, int ch) {
    store_st *s = w->st;
    int n = spm_list_ports(st_pkgs, 64);
    int rows = (n + 1) / 2, content = rows * (CARD_H + 12) + 12, view = ch - ST_HEAD;
    if (s->scroll > content - view) s->scroll = content - view;
    if (s->scroll < 0) s->scroll = 0;
    g_fill(g, 0, 0, cw, ch, 0xeef2f7);
    gctx lg = g_sub(g, 0, ST_HEAD, cw, view);
    for (int i = 0; i < n; i++) {
        spm_pkg *p = &st_pkgs[i];
        int x, y, cwid;
        card_rect(i, cw, &x, &y, &cwid);
        y -= ST_HEAD + s->scroll;
        if (y + CARD_H < 0 || y > view) continue;
        g_rrect(&lg, x, y, cwid, CARD_H, 10, 0xdbe2ea);
        g_rrect(&lg, x + 1, y + 1, cwid - 2, CARD_H - 2, 9, 0xffffff);
        uint32_t c = pkg_color(p->name);
        g_rrect_grad(&lg, x + 14, y + 14, 46, 46, 12, g_mix(c, 0xffffff, 60), c, 0);
        char ini[2] = { (char)(p->name[0] >= 'a' && p->name[0] <= 'z' ? p->name[0] - 32 : p->name[0]), 0 };
        if (!strncmp(p->name, "lib", 3)) ini[0] = 'L';
        g_text_center(&lg, &font_ui_big, x + 14, y + 25, 46, ini, 0xffffff);
        g_text(&lg, &font_ui_bold, x + 72, y + 14, p->name, 0x1d2733);
        char meta[96];
        ksnprintf(meta, sizeof meta, "v%s  %s%s%s", p->version, p->type, p->depends[0] ? "  needs " : "", p->depends);
        g_text_fit(&lg, &font_ui, x + 72, y + 33, cwid - 84, meta, 0x7b8794);
        g_text_fit(&lg, &font_ui, x + 72, y + 52, cwid - 84, p->desc, 0x3b4654);
        int bx[2], bw[2], nb, sty[2];
        const char *lab[2];
        char cmd[2][64];
        store_buttons(p, x, y, cwid, bx, bw, &nb, lab, sty, cmd);
        if (p->installed) g_text(&lg, &font_ui_bold, x + 72, y + 76, "installed", 0x2ea44f);
        for (int b = 0; b < nb; b++)
            ui_button(&lg, bx[b], y + 70, bw[b], 26, lab[b], sty[b], in_rect(w->mx, w->my - ST_HEAD, bx[b], y + 70, bw[b], 26) && w->my >= ST_HEAD);
    }
    ui_scrollbar(g, cw - 13, ST_HEAD + 4, view - 8, content, view, s->scroll);
    /* header drawn last so cards scroll under it */
    g_hgrad(g, 0, 0, cw, ST_HEAD, 0x1f9d55, 0x0e7fb8);
    draw_icon(g, IC_STORE, 18, 16, 52);
    g_text(g, &font_ui_big, 84, 18, "Slop Store", 0xffffff);
    g_text(g, &font_ui, 85, 46, "The finest slop, compiled from source on your machine. Free, as in slop.", 0xe2fff0);
}
static void store_mouse(win *w, int x, int y, int btn, int down) {
    store_st *s = w->st;
    if (btn != 1 || down != 1) return;
    int cw, ch;
    wm_client_size(w, &cw, &ch);
    int n = spm_list_ports(st_pkgs, 64), view = ch - ST_HEAD;
    int content = ((n + 1) / 2) * (CARD_H + 12) + 12;
    if (x >= cw - 14 && y >= ST_HEAD) { s->scroll = ui_scrollbar_click(y, ST_HEAD + 4, view - 8, content, view, s->scroll); return; }
    if (y < ST_HEAD) return;
    for (int i = 0; i < n; i++) {
        int cx, cy, cwid;
        card_rect(i, cw, &cx, &cy, &cwid);
        cy -= s->scroll;
        int bx[2], bw[2], nb, sty[2];
        const char *lab[2];
        char cmd[2][64];
        store_buttons(&st_pkgs[i], cx, cy, cwid, bx, bw, &nb, lab, sty, cmd);
        for (int b = 0; b < nb; b++)
            if (in_rect(x, y, bx[b], cy + 70, bw[b], 26)) { term_inject(cmd[b]); return; }
    }
}
static void store_wheel(win *w, int dz) { store_st *s = w->st; s->scroll += dz * 60; }
static void store_key(win *w, int k) {
    store_st *s = w->st;
    if (k == K_DOWN) s->scroll += 40;
    if (k == K_UP) s->scroll -= 40;
    if (k == K_PGDN) s->scroll += 300;
    if (k == K_PGUP) s->scroll -= 300;
}
void app_store(void) {
    win *w = wm_open("Slop Store", IC_STORE, 700, 520);
    if (!w) return;
    store_st *s = kcalloc(sizeof *s);
    if (!s) { wm_close(w); return; }
    w->st = s;
    w->paint = store_paint; w->mouse = store_mouse; w->wheel = store_wheel; w->key = store_key;
    w->minw = 560; w->minh = 300;
}

/* ================= SlopPaint ================= */
#define PW 600
#define PH 380
typedef struct { surface canvas; int color, size, lx, ly, drawing; } paint_st;
static const uint32_t paint_cols[] = { 0x111111, 0xffffff, 0xe74856, 0xf7630c, 0xf9c80e, 0x16c60c, 0x0e9aa7, 0x3b78ff,
                                       0x7a5af8, 0xb4009e, 0x8b5a2b, 0x767676, 0xffb3c7, 0xa8e6a1, 0x9fd0ff, 0x39ff14 };
static void paint_paint(win *w, const gctx *g, int cw, int ch) {
    paint_st *p = w->st;
    g_vgrad(g, 0, 0, cw, 44, 0xffffff, 0xeef2f7);
    g_fill(g, 0, 44, cw, 1, 0xd5dbe3);
    for (int i = 0; i < 16; i++) {
        int x = 10 + i * 26;
        if (i == p->color) g_rrect(g, x - 3, 7, 28, 30, 6, 0x1a64dc);
        g_rrect(g, x, 10, 22, 24, 5, 0xb9c2ce);
        g_rrect(g, x + 1, 11, 20, 22, 4, paint_cols[i]);
    }
    static const int sizes[] = { 2, 6, 14 };
    for (int i = 0; i < 3; i++) {
        int x = 436 + i * 34;
        g_rrect(g, x, 8, 30, 28, 6, p->size == sizes[i] ? 0x1a64dc : 0xdbe2ea);
        g_rrect(g, x + 1, 9, 28, 26, 5, 0xffffff);
        g_circle(g, x + 15, 22, sizes[i] / 2 + 1, 0x1d2733);
    }
    ui_button(g, cw - 80, 9, 70, 26, "Clear", BTN_RED, in_rect(w->mx, w->my, cw - 80, 9, 70, 26));
    g_fill(g, 0, 45, cw, ch - 45, 0xc9d2dd);
    int ox = (cw - PW) / 2, oy = 45 + (ch - 45 - PH) / 2;
    g_shadow(g, ox, oy, PW, PH, 1, 6, 70);
    g_blit(g, ox, oy, &p->canvas);
}
static void paint_mouse(win *w, int x, int y, int btn, int down) {
    paint_st *p = w->st;
    int cw, ch;
    wm_client_size(w, &cw, &ch);
    if (down == 0) { p->drawing = 0; return; }
    if (down == 1 && y < 45) {
        for (int i = 0; i < 16; i++) if (in_rect(x, y, 10 + i * 26, 10, 22, 24)) p->color = i;
        static const int sizes[] = { 2, 6, 14 };
        for (int i = 0; i < 3; i++) if (in_rect(x, y, 436 + i * 34, 8, 30, 28)) p->size = sizes[i];
        if (in_rect(x, y, cw - 80, 9, 70, 26)) memset32(p->canvas.px, 0xffffff, PW * PH);
        return;
    }
    int ox = (cw - PW) / 2, oy = 45 + (ch - 45 - PH) / 2;
    int px = x - ox, py = y - oy;
    gctx cg = { &p->canvas, 0, 0, 0, 0, PW, PH };
    uint32_t c = btn == 2 ? 0xffffff : paint_cols[p->color];
    if (down == 1 || !p->drawing) { g_circle(&cg, px, py, p->size / 2, c); p->drawing = 1; }
    else g_line(&cg, p->lx, p->ly, px, py, p->size, c);
    p->lx = px; p->ly = py;
}
static void paint_closed(win *w) { paint_st *p = w->st; kfree(p->canvas.px); }
void app_paint(void) {
    win *w = wm_open("SlopPaint", IC_PAINT, PW + 40, PH + 45 + 30);
    if (!w) return;
    paint_st *p = kcalloc(sizeof *p);
    uint32_t *px = p ? kmalloc(PW * PH * 4) : 0;
    if (!px) { kfree(p); wm_close(w); return; }
    p->canvas.w = PW; p->canvas.h = PH; p->canvas.px = px;
    memset32(px, 0xffffff, PW * PH);
    gctx cg = { &p->canvas, 0, 0, 0, 0, PW, PH };
    g_text(&cg, &font_ui_huge, 150, 140, "make slop art", 0xf2f4f7);
    p->size = 6;
    w->st = p;
    w->resizable = 0;
    w->paint = paint_paint; w->mouse = paint_mouse; w->closed = paint_closed;
}

/* ================= Slopsweeper ================= */
#define MS_N 9
#define MS_MINES 10
#define MS_CELL 28
typedef struct { uint8_t mine[MS_N][MS_N], open[MS_N][MS_N], flag[MS_N][MS_N]; int placed, over, won, opened, flags; uint32_t start, end; } mines_st;
static int ms_count(mines_st *m, int x, int y) {
    int c = 0;
    for (int dy = -1; dy <= 1; dy++)
        for (int dx = -1; dx <= 1; dx++) {
            int nx = x + dx, ny = y + dy;
            if (nx >= 0 && ny >= 0 && nx < MS_N && ny < MS_N && m->mine[ny][nx]) c++;
        }
    return c;
}
static void ms_reset(mines_st *m) { memset(m, 0, sizeof *m); }
static void ms_reveal(mines_st *m, int x, int y) {
    static int stack[MS_N * MS_N][2];
    int sp = 0;
    stack[sp][0] = x; stack[sp][1] = y; sp++;
    while (sp) {
        sp--;
        int cx = stack[sp][0], cy = stack[sp][1];
        if (m->open[cy][cx] || m->flag[cy][cx]) continue;
        m->open[cy][cx] = 1;
        m->opened++;
        if (ms_count(m, cx, cy)) continue;
        for (int dy = -1; dy <= 1; dy++)
            for (int dx = -1; dx <= 1; dx++) {
                int nx = cx + dx, ny = cy + dy;
                if (nx >= 0 && ny >= 0 && nx < MS_N && ny < MS_N && !m->open[ny][nx] && sp < MS_N * MS_N) {
                    stack[sp][0] = nx; stack[sp][1] = ny; sp++;
                }
            }
    }
}
static void mines_paint(win *w, const gctx *g, int cw, int ch) {
    mines_st *m = w->st;
    (void)ch;
    g_fill(g, 0, 0, cw, ch, 0xdfe6ee);
    int gx = (cw - MS_N * MS_CELL) / 2;
    g_rrect(g, gx, 10, MS_N * MS_CELL, 40, 8, 0x1d2733);
    char buf[16];
    ksnprintf(buf, sizeof buf, "%03d", MS_MINES - m->flags);
    g_text(g, &font_ui_big, gx + 12, 19, buf, 0xff4d4d);
    uint32_t secs = !m->placed ? 0 : ((m->over || m->won) ? m->end : de_now()) - m->start;
    ksnprintf(buf, sizeof buf, "%03u", secs / 1000 > 999 ? 999 : secs / 1000);
    g_text(g, &font_ui_big, gx + MS_N * MS_CELL - 52, 19, buf, 0xff4d4d);
    int fx = cw / 2;
    g_circle(g, fx, 30, 15, 0x1d2733);
    g_circle(g, fx, 30, 14, 0xffd43b);
    if (m->over) {
        g_line(g, fx - 7, 23, fx - 3, 27, 1, 0x1d2733); g_line(g, fx - 3, 23, fx - 7, 27, 1, 0x1d2733);
        g_line(g, fx + 3, 23, fx + 7, 27, 1, 0x1d2733); g_line(g, fx + 7, 23, fx + 3, 27, 1, 0x1d2733);
        g_fill(g, fx - 5, 36, 10, 2, 0x1d2733);
    } else if (m->won) {
        g_fill(g, fx - 10, 24, 20, 4, 0x1d2733); g_fill(g, fx - 9, 27, 7, 3, 0x1d2733); g_fill(g, fx + 2, 27, 7, 3, 0x1d2733);
        g_line(g, fx - 6, 35, fx, 38, 1, 0x1d2733); g_line(g, fx, 38, fx + 6, 35, 1, 0x1d2733);
    } else {
        g_circle(g, fx - 5, 26, 2, 0x1d2733); g_circle(g, fx + 5, 26, 2, 0x1d2733);
        g_line(g, fx - 6, 34, fx, 37, 1, 0x1d2733); g_line(g, fx, 37, fx + 6, 34, 1, 0x1d2733);
    }
    static const uint32_t ncol[9] = { 0, 0x1a64dc, 0x2ea44f, 0xe0442c, 0x0a2a6b, 0x8b1a1a, 0x0e9aa7, 0x111111, 0x767676 };
    for (int y = 0; y < MS_N; y++)
        for (int x = 0; x < MS_N; x++) {
            int px = gx + x * MS_CELL, py = 60 + y * MS_CELL;
            if (m->open[y][x] || ((m->over) && m->mine[y][x])) {
                g_fill(g, px, py, MS_CELL, MS_CELL, 0xf7f9fb);
                g_rect_line(g, px, py, MS_CELL, MS_CELL, 0xd3dbe4);
                if (m->mine[y][x]) {
                    if (m->open[y][x]) g_fill(g, px + 1, py + 1, MS_CELL - 2, MS_CELL - 2, 0xff8a80);
                    draw_icon(g, IC_MINES, px + 4, py + 4, 20);
                } else {
                    int c = ms_count(m, x, y);
                    if (c) { char s[2] = { (char)('0' + c), 0 }; g_text_center(g, &font_ui_big, px, py + 3, MS_CELL, s, ncol[c]); }
                }
            } else {
                int hov = in_rect(w->mx, w->my, px, py, MS_CELL, MS_CELL) && !m->over && !m->won;
                g_rrect_grad(g, px + 1, py + 1, MS_CELL - 2, MS_CELL - 2, 4, hov ? 0xb9d7ff : 0xa9c8f2, hov ? 0x6fa6f5 : 0x5f8fdc, 0);
                if (m->flag[y][x]) {
                    g_fill(g, px + 11, py + 6, 2, 16, 0x1d2733);
                    g_fill(g, px + 13, py + 6, 8, 7, 0xe0442c);
                }
            }
        }
    const char *msg = m->won ? "you won! a true slop master." : m->over ? "boom. that was the slop mine." : "left click: dig   right click: flag";
    g_text_center(g, &font_ui, 0, 60 + MS_N * MS_CELL + 10, cw, msg, 0x3b4654);
}
static void mines_mouse(win *w, int x, int y, int btn, int down) {
    mines_st *m = w->st;
    if (down != 1) return;
    int cw, ch;
    wm_client_size(w, &cw, &ch);
    if ((x - cw / 2) * (x - cw / 2) + (y - 30) * (y - 30) < 16 * 16) { ms_reset(m); return; }
    int gx = (cw - MS_N * MS_CELL) / 2;
    int cx = (x - gx) / MS_CELL, cy = (y - 60) / MS_CELL;
    if (x < gx || y < 60 || cx >= MS_N || cy >= MS_N || m->over || m->won) return;
    if (btn == 2) {
        if (!m->open[cy][cx]) { m->flag[cy][cx] = !m->flag[cy][cx]; m->flags += m->flag[cy][cx] ? 1 : -1; }
        return;
    }
    if (m->flag[cy][cx]) return;
    if (!m->placed) {
        int n = 0;
        while (n < MS_MINES) {
            int rx = (int)(rng() % MS_N), ry = (int)(rng() % MS_N);
            if (m->mine[ry][rx] || (rx >= cx - 1 && rx <= cx + 1 && ry >= cy - 1 && ry <= cy + 1)) continue;
            m->mine[ry][rx] = 1; n++;
        }
        m->placed = 1; m->start = de_now();
    }
    if (m->mine[cy][cx]) { m->open[cy][cx] = 1; m->over = 1; m->end = de_now(); return; }
    ms_reveal(m, cx, cy);
    if (m->opened == MS_N * MS_N - MS_MINES) { m->won = 1; m->end = de_now(); }
}
void app_mines(void) {
    win *w = wm_open("Slopsweeper", IC_MINES, MS_N * MS_CELL + 40, 60 + MS_N * MS_CELL + 36);
    if (!w) return;
    mines_st *m = kcalloc(sizeof *m);
    if (!m) { wm_close(w); return; }
    w->st = m;
    w->resizable = 0;
    w->paint = mines_paint; w->mouse = mines_mouse;
}

/* ================= About ================= */
static void about_paint(win *w, const gctx *g, int cw, int ch) {
    g_vgrad(g, 0, 0, cw, 120, 0x2f7ff5, 0x1552b5);
    draw_icon(g, IC_LOGO, 24, 22, 72);
    g_text(g, &font_ui_huge, 108, 26, "SlopOS", 0xffffff);
    g_text(g, &font_ui, 110, 84, SLOPOS_VERSION "  with SlopDE 1.0 \"Slop Hills\"", 0xdbe9ff);
    size_t total, used;
    heap_stats(&total, &used);
    uint32_t up = timer_ms() / 1000;
    spm_pkg pk[64];
    int n = spm_list_ports(pk, 64), inst = 0;
    for (int i = 0; i < n; i++) inst += pk[i].installed;
    char lines[6][96];
    ksnprintf(lines[0], 96, "Kernel        slopkernel (i386, monolithic, vibes-based)");
    ksnprintf(lines[1], 96, "Desktop       SlopDE on a %dx%d framebuffer", scr_w, scr_h);
    ksnprintf(lines[2], 96, "Memory        %u KiB used of %u KiB", (uint32_t)(used / 1024), (uint32_t)(total / 1024));
    ksnprintf(lines[3], 96, "Uptime        %u min %u s", up / 60, up % 60);
    ksnprintf(lines[4], 96, "Packages      %d installed, %d in the ports tree", inst, n);
    ksnprintf(lines[5], 96, "Slop level    maximum. zero mistakes.");
    for (int i = 0; i < 6; i++) g_text(g, &font_ui, 24, 138 + i * 22, lines[i], 0x1d2733);
    ui_button(g, cw - 104, ch - 44, 90, 30, "OK", BTN_BLUE, in_rect(w->mx, w->my, cw - 104, ch - 44, 90, 30));
}
static void about_mouse(win *w, int x, int y, int btn, int down) {
    int cw, ch;
    wm_client_size(w, &cw, &ch);
    if (btn == 1 && down == 1 && in_rect(x, y, cw - 104, ch - 44, 90, 30)) wm_close(w);
}
static void about_key(win *w, int k) { if (k == '\n' || k == 27) wm_close(w); }
void app_about(void) {
    win *w = wm_open("About SlopOS", IC_ABOUT, 480, 330);
    if (!w) return;
    w->resizable = 0;
    w->paint = about_paint; w->mouse = about_mouse; w->key = about_key;
}
