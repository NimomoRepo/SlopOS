/* SlopDE: the desktop of SlopOS. A display server, window manager, desktop,
 * taskbar and start menu in one Linux process: it draws on /dev/fb0, reads
 * the keyboard and mouse from /dev/input/event*, and runs every Terminal as
 * its own process on a pseudo-terminal. */
#include "de.h"
#include "de_internal.h"
#include "paths.h"
#include "console.h"
#include "lib.h"
#include "timer.h"
#include "rtc.h"
#include "shell.h"
#include <unistd.h>
#include <stdio.h>
#include <fcntl.h>
#include <signal.h>
#include <poll.h>
#include <stdlib.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <linux/fb.h>
#include <linux/kd.h>
#include <linux/input.h>
#include "x11.h"

int de_active;
int scr_w, scr_h;
int de_solo;                 /* one app, no desktop: `slopde --app NAME` in its own X11 window */
static win *solo_win;
static int use_x11;
static char shown_title[64] __attribute__((unused));

#define MAXWIN 24
static win wins[MAXWIN];
static win *z[MAXWIN];       /* bottom .. top */
static int nz;
static surface wall;
static int dirty, mouse_moved;
static int mx, my, mbtn;
static uint32_t last_render, balloon_until;
static int last_min = -1;
static int menu_open;
static int hover_key = -1;

enum { DRAG_NONE, DRAG_MOVE, DRAG_SIZE, DRAG_CLIENT };
static int drag, drag_dx, drag_dy, drag_btn;
static win *drag_win;
static int sel_icon = -1, last_click_icon = -1;
static uint32_t last_click_t;

uint32_t de_now(void) { return timer_ms(); }
void de_dirty(void) { dirty = 1; }
int in_rect(int px, int py, int x, int y, int w, int h) { return px >= x && py >= y && px < x + w && py < y + h; }

/* ---------- wallpaper: "Slop Hills" ---------- */
static void make_wallpaper(void) {
    wall.w = scr_w; wall.h = scr_h;
    wall.px = kmalloc((size_t)scr_w * scr_h * 4);
    if (!wall.px) return;
    gctx g = { &wall, 0, 0, 0, 0, scr_w, scr_h };
    int horizon = scr_h * 62 / 100;
    g_vgrad(&g, 0, 0, scr_w, horizon + 60, 0x1f5fcf, 0x9fd0ff);
    /* sun glow */
    int sx = scr_w * 78 / 100, sy = scr_h * 18 / 100;
    for (int y = sy - 220; y < sy + 220; y++)
        for (int x = sx - 220; x < sx + 220; x++) {
            int d2 = (x - sx) * (x - sx) + (y - sy) * (y - sy);
            if (d2 >= 220 * 220 || x < 0 || y < 0 || x >= scr_w || y >= scr_h) continue;
            int a = 150 - d2 * 150 / (220 * 220);
            wall.px[y * scr_w + x] = g_mix(wall.px[y * scr_w + x], 0xfff6d6, a);
        }
    /* clouds: clusters of soft blobs */
    static const int cl[][4] = { {18, 20, 80, 26}, {24, 17, 60, 22}, {13, 22, 55, 18}, {55, 28, 90, 22}, {62, 25, 60, 20},
                                 {48, 31, 50, 15}, {88, 34, 70, 18}, {35, 42, 70, 14}, {42, 40, 50, 14} };
    for (unsigned c = 0; c < sizeof cl / sizeof cl[0]; c++) {
        int cx = scr_w * cl[c][0] / 100, cy = scr_h * cl[c][1] / 100, rx = cl[c][2] * scr_w / 1024, ry = cl[c][3] * scr_h / 768;
        for (int y = cy - ry; y < cy + ry; y++)
            for (int x = cx - rx; x < cx + rx; x++) {
                if (x < 0 || y < 0 || x >= scr_w || y >= scr_h) continue;
                int nx = (x - cx) * 256 / rx, ny = (y - cy) * 256 / ry;
                int d = nx * nx + ny * ny;
                if (d >= 65536) continue;
                int a = (65536 - d) * 200 / 65536;
                wall.px[y * scr_w + x] = g_mix(wall.px[y * scr_w + x], 0xffffff, a);
            }
    }
    /* hills */
    for (int x = 0; x < scr_w; x++) {
        float fx = (float)x;
        int back = horizon - 10 + (int)(30 * fsin(fx / 170.0f + 2.0f) + 14 * fsin(fx / 61.0f));
        int front = horizon + 40 + (int)(46 * fsin(fx / 260.0f + 0.6f) + 12 * fsin(fx / 97.0f + 1.3f));
        for (int y = back; y < scr_h; y++) {
            if (y < 0) continue;
            int t = (y - back) * 255 / (scr_h - back + 1);
            wall.px[y * scr_w + x] = g_mix(0x7fc65a, 0x3d8f37, t);
        }
        for (int y = front; y < scr_h; y++) {
            if (y < 0) continue;
            int t = (y - front) * 255 / (scr_h - front + 1);
            uint32_t c = g_mix(0x5fbf3a, 0x1f6d22, t);
            if (y - front < 3) c = g_mix(c, 0xb8f08a, 120 - (y - front) * 40);   /* sunlit rim */
            wall.px[y * scr_w + x] = c;
        }
    }
    g_text(&g, &font_ui_big, scr_w - 150, scr_h - TASKBAR_H - 38, "SlopOS", 0x2f7f2a);
    g_text(&g, &font_ui_bold, scr_w - 82, scr_h - TASKBAR_H - 33, SLOPOS_VERSION, 0x2f7f2a);
}

/* ---------- windows ---------- */
win *wm_focused(void) { return nz ? z[nz - 1] : 0; }
static int zindex(win *w) { for (int i = 0; i < nz; i++) if (z[i] == w) return i; return -1; }
void wm_focus(win *w) {
    int i = zindex(w);
    if (i < 0) return;
    for (; i < nz - 1; i++) z[i] = z[i + 1];
    z[nz - 1] = w;
    w->minimized = 0;
    dirty = 1;
}
void wm_restore(win *w) { w->minimized = 0; wm_focus(w); }
void wm_client_size(win *w, int *cw, int *ch) { *cw = w->w - 2 * BORDER; *ch = w->h - TITLE_H - BORDER; }
win *wm_open(const char *title, int icon, int cw, int ch) {
    win *w = 0;
    for (int i = 0; i < MAXWIN; i++) if (!wins[i].used) { w = &wins[i]; break; }
    if (!w) { msgbox("Too much slop", "You have too many windows open.\nClose some slop first."); return 0; }
    memset(w, 0, sizeof *w);
    w->used = 1;
    kstrlcpy(w->title, title, sizeof w->title);
    w->icon = icon;
    w->w = cw + 2 * BORDER; w->h = ch + TITLE_H + BORDER;
    if (w->w > scr_w) w->w = scr_w;
    if (w->h > scr_h - TASKBAR_H) w->h = scr_h - TASKBAR_H;
    static int cascade;
    w->x = (scr_w - w->w) / 2 + (cascade % 6) * 26 - 60;
    w->y = (scr_h - TASKBAR_H - w->h) / 2 + (cascade % 6) * 22 - 50;
    cascade++;
    if (w->x < 0) w->x = 0;
    if (w->y < 0) w->y = 0;
    if (w->x + w->w > scr_w) w->x = scr_w - w->w;
    if (w->y + w->h > scr_h - TASKBAR_H) w->y = scr_h - TASKBAR_H - w->h;
    w->resizable = 1;
    w->minw = 220; w->minh = 140;
    w->mx = w->my = -1;
    z[nz++] = w;
    dirty = 1;
    return w;
}
void wm_close(win *w) {
    if (w->closed) w->closed(w);
    if (w->st) kfree(w->st);
    int i = zindex(w);
    if (i >= 0) { for (; i < nz - 1; i++) z[i] = z[i + 1]; nz--; }
    if (drag_win == w) { drag = DRAG_NONE; drag_win = 0; }
    w->used = 0;
    dirty = 1;
}
static void toggle_max(win *w) {
    if (!w->resizable) return;
    if (w->maximized) { w->x = w->rx; w->y = w->ry; w->w = w->rw; w->h = w->rh; w->maximized = 0; }
    else { w->rx = w->x; w->ry = w->y; w->rw = w->w; w->rh = w->h; w->x = 0; w->y = 0; w->w = scr_w; w->h = scr_h - TASKBAR_H; w->maximized = 1; }
    dirty = 1;
}

/* title bar buttons: 0 min, 1 max, 2 close */
static void tb_button_rect(win *w, int which, int *x, int *y) {
    int bx = w->x + w->w - 8 - 26;
    if (which == 1) bx -= 30;
    if (which == 0) bx -= w->resizable ? 60 : 30;
    *x = bx; *y = w->y + 4;
}

/* ---------- widgets ---------- */
void ui_button(const gctx *g, int x, int y, int w, int h, const char *label, int style, int hover) {
    uint32_t top = 0xfdfdfd, bot = 0xe6e9ee, line = 0xb9c2ce, txt = 0x1d2733;
    if (style == BTN_GREEN) { top = 0x48c75a; bot = 0x2a9d3b; line = 0x23812f; txt = 0xffffff; }
    if (style == BTN_BLUE) { top = 0x3c8cff; bot = 0x1a64dc; line = 0x1552b5; txt = 0xffffff; }
    if (style == BTN_RED) { top = 0xf0614f; bot = 0xc93a28; line = 0xa52b1b; txt = 0xffffff; }
    if (style == BTN_FLAT) { top = bot = 0xeef1f5; line = 0xd5dbe3; }
    if (hover) { top = g_mix(top, 0xffffff, 50); bot = g_mix(bot, 0xffffff, 40); }
    g_rrect(g, x, y, w, h, 6, line);
    g_rrect_grad(g, x + 1, y + 1, w - 2, h - 2, 5, top, bot, 0);
    g_text_center(g, &font_ui_bold, x, y + (h - font_ui_bold.line) / 2 + 1, w, label, txt);
}
void ui_field(const gctx *g, int x, int y, int w, int h, const char *text, int focused) {
    g_rrect(g, x, y, w, h, 5, focused ? 0x3c8cff : 0xc3cad4);
    g_rrect(g, x + 1, y + 1, w - 2, h - 2, 4, 0xffffff);
    gctx c = g_sub(g, x + 8, y, w - 16, h);
    int tw = g_text_w(&font_ui, text);
    int off = tw > w - 20 ? tw - (w - 20) : 0;
    int ty = (h - font_ui.line) / 2 + 1;
    g_text(&c, &font_ui, -off, ty, text, 0x1d2733);
    if (focused && (de_now() / 500) % 2 == 0) g_fill(&c, tw - off + 1, ty, 1, font_ui.line - 2, 0x1d2733);
}
void ui_scrollbar(const gctx *g, int x, int y, int h, int content, int view, int scroll) {
    if (content <= view) return;
    g_rrect(g, x, y, 10, h, 5, 0xe8ebef);
    int th = h * view / content;
    if (th < 24) th = 24;
    int ty = y + (h - th) * scroll / (content - view);
    g_rrect(g, x + 1, ty, 8, th, 4, 0xa9b3c0);
}
int ui_scrollbar_click(int py, int y, int h, int content, int view, int scroll) {
    if (content <= view) return 0;
    int th = h * view / content;
    if (th < 24) th = 24;
    int ty = y + (h - th) * scroll / (content - view);
    if (py < ty) scroll -= view;
    else if (py > ty + th) scroll += view;
    if (scroll > content - view) scroll = content - view;
    if (scroll < 0) scroll = 0;
    return scroll;
}

/* ---------- icons, drawn procedurally ---------- */
void draw_icon(const gctx *gg, int id, int x, int y, int s) {
    gctx g = g_sub(gg, x, y, s, s);
#define S(v) ((v) * s / 32)
    switch (id) {
    case IC_TERM:
        g_rrect(&g, S(2), S(4), S(28), S(24), S(4), 0x2b2f36);
        g_rrect(&g, S(3), S(9), S(26), S(18), S(3), 0x111418);
        g_line(&g, S(7), S(13), S(12), S(17), s >= 24 ? 2 : 1, 0x39ff14);
        g_line(&g, S(12), S(17), S(7), S(21), s >= 24 ? 2 : 1, 0x39ff14);
        g_fill(&g, S(14), S(21), S(8), S(2) ? S(2) : 1, 0x39ff14);
        g_circle(&g, S(6), S(6), S(1) ? S(1) : 1, 0xff5f57);
        g_circle(&g, S(10), S(6), S(1) ? S(1) : 1, 0xfebc2e);
        break;
    case IC_FILES: case IC_FOLDER:
        g_rrect(&g, S(2), S(6), S(12), S(6), S(2), 0xd99a0b);
        g_rrect_grad(&g, S(2), S(9), S(28), S(19), S(3), 0xffd965, 0xf2ae0c, 0);
        if (id == IC_FILES) { g_circle(&g, S(22), S(21), S(6), 0x2ea44f); g_circle(&g, S(22), S(21), S(3), 0xffffff); }
        break;
    case IC_FILE: case IC_DOC: case IC_SLOP: case IC_PAD: case IC_PROG:
        g_rrect(&g, S(6), S(2), S(20), S(28), S(2), 0x9aa5b4);
        g_rrect(&g, S(7), S(3), S(18), S(26), S(2), 0xffffff);
        if (id == IC_PAD) { g_fill(&g, S(7), S(3), S(18), S(5), 0x2f7ff5); for (int i = 0; i < 4; i++) g_fill(&g, S(10), S(12 + i * 4), S(12), 1, 0x9ec5ff); }
        else if (id == IC_SLOP) { g_circle(&g, S(16), S(18), S(7), 0x39c429); g_circle(&g, S(14), S(16), S(2), 0xd8ffd0); }
        else if (id == IC_PROG) { g_rrect(&g, S(9), S(10), S(14), S(12), S(2), 0x2b2f36); g_fill(&g, S(11), S(15), S(6), S(2) ? S(2) : 1, 0x39ff14); }
        else for (int i = 0; i < 5; i++) g_fill(&g, S(10), S(9 + i * 4), S(i == 4 ? 7 : 12), 1, 0xb8c1cc);
        break;
    case IC_STORE:
        g_rrect_line(&g, S(10), S(3), S(12), S(12), S(6), 0xb35a00);
        g_rrect_grad(&g, S(4), S(9), S(24), S(20), S(4), 0xffa63d, 0xf06a00, 0);
        g_text_center(&g, s >= 32 ? &font_ui_big : &font_ui_bold, 0, S(11), s, "S", 0xffffff);
        break;
    case IC_PAINT:
        g_circle(&g, S(16), S(16), S(13), 0xf2dfb8);
        g_circle(&g, S(10), S(12), S(3), 0xe74856);
        g_circle(&g, S(17), S(9), S(3), 0x3b78ff);
        g_circle(&g, S(23), S(14), S(3), 0x16c60c);
        g_circle(&g, S(21), S(22), S(3), 0xf9c80e);
        g_circle(&g, S(11), S(21), S(3), 0xffffff);
        break;
    case IC_MINES:
        g_line(&g, S(16), S(4), S(16), S(28), S(3), 0x222222);
        g_line(&g, S(4), S(16), S(28), S(16), S(3), 0x222222);
        g_line(&g, S(8), S(8), S(24), S(24), S(3), 0x222222);
        g_line(&g, S(24), S(8), S(8), S(24), S(3), 0x222222);
        g_circle(&g, S(16), S(16), S(9), 0x2b2b2b);
        g_circle(&g, S(13), S(13), S(3), 0xffffff);
        break;
    case IC_ABOUT: case IC_INFO:
        g_circle(&g, S(16), S(16), S(14), 0x1a64dc);
        g_circle(&g, S(16), S(9), S(2) ? S(2) : 1, 0xffffff);
        g_fill(&g, S(14), S(13), S(4), S(11), 0xffffff);
        break;
    case IC_BIN:
        g_rrect(&g, S(6), S(5), S(20), S(4), S(2), 0x7e8fa3);
        g_rrect_grad(&g, S(8), S(9), S(16), S(20), S(3), 0xc9d6e4, 0x8ea2b8, 0);
        for (int i = 0; i < 3; i++) g_fill(&g, S(12 + i * 4), S(12), 1, S(14), 0x6a7d92);
        g_circle(&g, S(16), S(18), S(4), 0x39c429);
        break;
    case IC_POWER: case IC_LOGOFF:
        g_circle(&g, S(16), S(16), S(14), id == IC_POWER ? 0xe0442c : 0xf29200);
        g_rrect_line(&g, S(9), S(9), S(14), S(14), S(7), 0xffffff);
        g_fill(&g, S(15), S(6), S(3), S(10), id == IC_POWER ? 0xe0442c : 0xf29200);
        g_fill(&g, S(15) + (S(3) > 2 ? 1 : 0), S(6), S(2) ? S(2) : 1, S(9), 0xffffff);
        break;
    case IC_PKG:
        g_rrect_grad(&g, S(4), S(8), S(24), S(20), S(2), 0xd8a065, 0xb0753a, 0);
        g_fill(&g, S(4), S(13), S(24), S(2) ? S(2) : 1, 0x9a6230);
        g_fill(&g, S(14), S(8), S(4), S(20), 0xf3d6a6);
        break;
    case IC_TASKS:
        g_rrect(&g, S(2), S(4), S(28), S(24), S(4), 0x1a64dc);
        g_rrect(&g, S(4), S(6), S(24), S(20), S(3), 0x0d1b2a);
        g_line(&g, S(6), S(20), S(11), S(14), s >= 24 ? 2 : 1, 0x39d353);
        g_line(&g, S(11), S(14), S(15), S(18), s >= 24 ? 2 : 1, 0x39d353);
        g_line(&g, S(15), S(18), S(20), S(9), s >= 24 ? 2 : 1, 0x39d353);
        g_line(&g, S(20), S(9), S(26), S(13), s >= 24 ? 2 : 1, 0x39d353);
        break;
    case IC_LOGO:
        g_circle(&g, S(16), S(19), S(10), 0x39d353);
        g_line(&g, S(16), S(3), S(9), S(15), S(3), 0x39d353);
        g_line(&g, S(16), S(3), S(23), S(15), S(3), 0x39d353);
        g_circle(&g, S(16), S(19), S(7), 0x2fb344);
        g_circle(&g, S(13), S(17), S(2) ? S(2) : 1, 0xe8ffe4);
        break;
    }
#undef S
}

/* ---------- desktop icons ---------- */
static const struct { const char *label; int icon; } desk[] = {
    { "My Slop", IC_FILES }, { "Terminal", IC_TERM }, { "Slop Store", IC_STORE }, { "SlopPad", IC_PAD },
    { "SlopPaint", IC_PAINT }, { "Slopsweeper", IC_MINES }, { "Task Manager", IC_TASKS }, { "Slop Bin", IC_BIN },
};
#define NDESK ((int)(sizeof desk / sizeof desk[0]))
static void desk_rect(int i, int *x, int *y) {
    int per = (scr_h - TASKBAR_H - 16) / 86;
    *x = 14 + (i / per) * 92; *y = 10 + (i % per) * 86;
}
static void open_desk(int i) {
    switch (i) {
    case 0: app_files(p_home); break;
    case 1: app_terminal(); break;
    case 2: app_store(); break;
    case 3: app_pad(0); break;
    case 4: app_paint(); break;
    case 5: app_mines(); break;
    case 6: app_tasks(); break;
    case 7: msgbox("Slop Bin", "The Slop Bin is full of perfectly good slop.\nEmptying it would be wasteful."); break;
    }
}

/* ---------- start menu ---------- */
#define MENU_W 420
#define MENU_H 556
#define MENU_LEFT 8
static const struct { const char *name, *desc; int icon; } menu_left[] = {
    { "Terminal", "slopsh, the shell", IC_TERM }, { "My Slop", "browse your files", IC_FILES },
    { "Slop Store", "packages, from source", IC_STORE }, { "SlopPad", "edit text and code", IC_PAD },
    { "SlopPaint", "make some art", IC_PAINT }, { "Slopsweeper", "a classic, slopped", IC_MINES },
    { "Linux Shell", "BusyBox sh, real Linux", IC_TERM }, { "Task Manager", "processes and memory", IC_TASKS },
};
static const struct { const char *name; int icon; } menu_right[] = {
    { "Home", IC_FOLDER }, { "Ports tree", IC_PKG }, { "Programs", IC_FOLDER }, { "SlopScript Guide", IC_DOC },
    { "System Info", IC_PROG }, { "About SlopOS", IC_ABOUT },
};
static int menu_y(void) { return scr_h - TASKBAR_H - MENU_H; }
static int menu_hit(int px, int py) {   /* 0-7 left, 10-15 right, 20 log off, 21 turn off, -1 none, -2 inside */
    int y0 = menu_y();
    if (!in_rect(px, py, 0, y0, MENU_W, MENU_H)) return -1;
    int ly = py - y0 - 64;
    if (px < 236 && ly >= 6 && ly < 6 + MENU_LEFT * 52) return (ly - 6) / 52;
    if (px >= 236 && ly >= 10 && ly < 10 + 6 * 40) return 10 + (ly - 10) / 40;
    if (py >= y0 + MENU_H - 50) {
        if (in_rect(px, py, MENU_W - 250, y0 + MENU_H - 44, 112, 34)) return 20;
        if (in_rect(px, py, MENU_W - 128, y0 + MENU_H - 44, 112, 34)) return 21;
    }
    return -2;
}
static void menu_action(int h) {
    menu_open = 0;
    dirty = 1;
    switch (h) {
    case 0: app_terminal(); break;
    case 1: app_files(p_home); break;
    case 2: app_store(); break;
    case 3: app_pad(0); break;
    case 4: app_paint(); break;
    case 5: app_mines(); break;
    case 6: app_linux_shell(); break;
    case 7: app_tasks(); break;
    case 10: app_files(p_home); break;
    case 11: app_files(p_ports); break;
    case 12: app_files(p_bin); break;
    case 13: app_pad(p_doc); break;
    case 14: term_inject("slopfetch; echo; uname -a; echo; free; echo; df -h /"); break;
    case 15: app_about(); break;
    case 20: de_logoff(); break;
    case 21: de_poweroff(); break;
    }
}
static void draw_menu(const gctx *g) {
    int y0 = menu_y();
    g_shadow(g, 0, y0, MENU_W, MENU_H, 8, 10, 120);
    g_rrect_grad(g, 0, y0, MENU_W, MENU_H, 8, 0x2f7ff5, 0x1552b5, 1);
    g_vgrad(g, 0, y0, MENU_W, 64, 0x3d8bfd, 0x1a64dc);
    g_circle(g, 34, y0 + 32, 21, 0xffffff);
    g_circle(g, 34, y0 + 32, 19, 0xf29200);
    g_text_center(g, &font_ui_big, 13, y0 + 19, 42, "S", 0xffffff);
    g_text(g, &font_ui_big, 66, y0 + 12, "slopper", 0xffffff);
    g_text(g, &font_ui, 67, y0 + 38, "root@slopbox", 0xcfe2ff);
    /* columns */
    g_fill(g, 2, y0 + 64, 234, MENU_H - 64 - 52, 0xffffff);
    g_fill(g, 236, y0 + 64, MENU_W - 238, MENU_H - 64 - 52, 0xdbe9fb);
    g_fill(g, 236, y0 + 64, 1, MENU_H - 64 - 52, 0xb7cdea);
    int h = menu_hit(mx, my);
    for (int i = 0; i < MENU_LEFT; i++) {
        int iy = y0 + 64 + 6 + i * 52;
        if (h == i) g_rrect(g, 6, iy, 226, 50, 6, 0x2f7ff5);
        draw_icon(g, menu_left[i].icon, 14, iy + 9, 32);
        g_text(g, &font_ui_bold, 56, iy + 9, menu_left[i].name, h == i ? 0xffffff : 0x1d2733);
        g_text(g, &font_ui, 56, iy + 27, menu_left[i].desc, h == i ? 0xdbe9ff : 0x6b7684);
    }
    for (int i = 0; i < 6; i++) {
        int iy = y0 + 64 + 10 + i * 40;
        if (h == 10 + i) g_rrect(g, 240, iy, MENU_W - 246, 38, 6, 0x2f7ff5);
        draw_icon(g, menu_right[i].icon, 248, iy + 7, 24);
        g_text(g, &font_ui_bold, 280, iy + 11, menu_right[i].name, h == 10 + i ? 0xffffff : 0x14315e);
    }
    /* footer */
    int fy = y0 + MENU_H - 44;
    for (int i = 0; i < 2; i++) {
        int bx = MENU_W - 250 + i * 122;
        if (h == 20 + i) g_rrect(g, bx, fy, 112, 34, 6, 0x4b93ff);
        draw_icon(g, i ? IC_POWER : IC_LOGOFF, bx + 6, fy + 5, 24);
        g_text(g, &font_ui_bold, bx + 36, fy + 9, i ? "Turn Off" : "Log Off", 0xffffff);
    }
}

/* ---------- taskbar ---------- */
#define START_W 118
static int task_w(void) {
    int n = 0;
    for (int i = 0; i < MAXWIN; i++) if (wins[i].used) n++;
    if (!n) return 0;
    int avail = scr_w - START_W - 150 - 16;
    int w = avail / n;
    return w > 180 ? 180 : w;
}
static win *task_hit(int px, int py) {
    if (py < scr_h - TASKBAR_H + 5) return 0;
    int tw = task_w(), x = START_W + 12;
    for (int i = 0; i < MAXWIN; i++) {
        if (!wins[i].used) continue;
        if (in_rect(px, py, x, scr_h - TASKBAR_H + 5, tw - 4, TASKBAR_H - 10)) return &wins[i];
        x += tw;
    }
    return 0;
}
static void draw_taskbar(const gctx *g) {
    int ty = scr_h - TASKBAR_H;
    g_vgrad(g, 0, ty, scr_w, TASKBAR_H, 0x2b6fe0, 0x1546b0);
    g_fill(g, 0, ty, scr_w, 1, 0x6aa4ff);
    /* start button */
    int hov = in_rect(mx, my, 0, ty, START_W, TASKBAR_H);
    uint32_t t = menu_open ? 0x2a9d3b : hov ? 0x5fd46f : 0x48c75a, b = menu_open ? 0x1f7a2c : hov ? 0x34ab45 : 0x2a9d3b;
    g_rrect_grad(g, -12, ty, START_W + 12, TASKBAR_H, 14, t, b, 0);
    draw_icon(g, IC_LOGO, 12, ty + 6, 30);
    g_text(g, &font_ui_big, 46, ty + 9, "slop", 0x0f4d18);
    g_text(g, &font_ui_big, 45, ty + 8, "slop", 0xffffff);
    /* tasks */
    int tw = task_w(), x = START_W + 12;
    win *f = wm_focused();
    for (int i = 0; i < MAXWIN; i++) {
        win *w = &wins[i];
        if (!w->used) continue;
        int active = w == f && !w->minimized;
        int h = in_rect(mx, my, x, ty + 5, tw - 4, TASKBAR_H - 10);
        uint32_t c0 = active ? 0x1a4fb0 : h ? 0x4d8ff5 : 0x3c7ff0, c1 = active ? 0x1d5cc9 : h ? 0x2f6fdc : 0x2a64d2;
        g_rrect_grad(g, x, ty + 5, tw - 4, TASKBAR_H - 10, 5, c0, c1, 0);
        if (!active) g_rrect_line(g, x, ty + 5, tw - 4, TASKBAR_H - 10, 5, 0x6aa4ff);
        draw_icon(g, w->icon, x + 7, ty + 12, 18);
        g_text_fit(g, &font_ui_bold, x + 30, ty + 13, tw - 42, w->title, 0xffffff);
        x += tw;
    }
    /* tray */
    int trx = scr_w - 138;
    g_vgrad(g, trx, ty + 1, 138, TASKBAR_H - 1, 0x1a98f0, 0x0e72c9);
    g_fill(g, trx, ty + 1, 1, TASKBAR_H - 1, 0x0b5aa8);
    draw_icon(g, IC_LOGO, trx + 10, ty + 12, 18);
    draw_icon(g, IC_PKG, trx + 32, ty + 12, 18);
    rtc_time tm;
    rtc_read(&tm);
    char clock[16];
    ksnprintf(clock, sizeof clock, "%02d:%02d", tm.hour, tm.min);
    g_text(g, &font_ui_bold, trx + 74, ty + 13, clock, 0xffffff);
    last_min = tm.min;
}

/* ---------- balloon ---------- */
static void draw_balloon(const gctx *g) {
    int bw = 330, bh = 96, bx = scr_w - bw - 12, by = scr_h - TASKBAR_H - bh - 14;
    g_shadow(g, bx, by, bw, bh, 8, 6, 90);
    g_rrect(g, bx, by, bw, bh, 9, 0x8a8a6a);
    g_rrect(g, bx + 1, by + 1, bw - 2, bh - 2, 8, 0xffffe4);
    for (int i = 0; i < 12; i++) {           /* the little tail pointing at the tray */
        g_fill(g, bx + bw - 90 + i, by + bh - 1 + i, 1, 1, 0x8a8a6a);
        g_fill(g, bx + bw - 89 + i, by + bh - 1 + i, 13 - i, 1, 0xffffe4);
        g_fill(g, bx + bw - 76, by + bh - 1 + i, 1, 1, 0x8a8a6a);
    }
    draw_icon(g, IC_INFO, bx + 12, by + 12, 20);
    g_text(g, &font_ui_bold, bx + 40, by + 13, "Welcome to SlopDE", 0x1d2733);
    g_text(g, &font_ui, bx + 14, by + 42, "Your desktop is now 100% slop. Click the", 0x333333);
    g_text(g, &font_ui, bx + 14, by + 60, "green slop button to get started.", 0x333333);
    g_text(g, &font_ui_bold, bx + bw - 22, by + 8, "x", 0x777777);
}

/* ---------- window drawing ---------- */
static void draw_window(const gctx *g, win *w, int active) {
    if (!w->maximized) g_shadow(g, w->x, w->y, w->w, w->h, 8, 10, active ? 140 : 80);
    uint32_t t0 = active ? 0x3d8bfd : 0x8fb0e6, t1 = active ? 0x0b5ed7 : 0x6f92cc;
    uint32_t edge = active ? 0x0b5ed7 : 0x6f92cc;
    g_rrect_grad(g, w->x, w->y, w->w, TITLE_H + 8, w->maximized ? 0 : 9, t0, t1, 1);
    g_fill(g, w->x, w->y + TITLE_H, w->w, w->h - TITLE_H, edge);
    g_fill(g, w->x, w->y + 1, w->w, 1, active ? 0x8cbcff : 0xb6cbee);  /* top highlight */
    draw_icon(g, w->icon, w->x + 9, w->y + 7, 18);
    int bx, by;
    tb_button_rect(w, 0, &bx, &by);
    gctx tg = g_sub(g, w->x, w->y, bx - w->x - 6, TITLE_H);
    g_text_fit(&tg, &font_ui_bold, 35, 9, bx - w->x - 45, w->title, 0x0a2a6b);
    g_text_fit(&tg, &font_ui_bold, 34, 8, bx - w->x - 45, w->title, 0xffffff);
    for (int b = 0; b < 3; b++) {
        if (b == 1 && !w->resizable) continue;
        tb_button_rect(w, b, &bx, &by);
        int hov = in_rect(mx, my, bx, by, 26, 22);
        uint32_t c0 = b == 2 ? 0xf0614f : 0x5a9cff, c1 = b == 2 ? 0xc93a28 : 0x1f68e0;
        if (!active) { c0 = b == 2 ? 0xd98c82 : 0xa9c2ea; c1 = b == 2 ? 0xc0675b : 0x8aa9dc; }
        if (hov) { c0 = g_mix(c0, 0xffffff, 70); c1 = g_mix(c1, 0xffffff, 50); }
        g_rrect(g, bx, by, 26, 22, 5, 0xffffff);
        g_rrect_grad(g, bx + 1, by + 1, 24, 20, 4, c0, c1, 0);
        if (b == 0) g_fill(g, bx + 8, by + 14, 10, 2, 0xffffff);
        if (b == 1) { g_rect_line(g, bx + 8, by + 6, 10, 10, 0xffffff); g_fill(g, bx + 8, by + 7, 10, 1, 0xffffff); }
        if (b == 2) { g_line(g, bx + 8, by + 6, bx + 17, by + 15, 2, 0xffffff); g_line(g, bx + 17, by + 6, bx + 8, by + 15, 2, 0xffffff); }
    }
    int cw, ch;
    wm_client_size(w, &cw, &ch);
    gctx cg = g_sub(g, w->x + BORDER, w->y + TITLE_H, cw, ch);
    g_fill(&cg, 0, 0, cw, ch, 0xf5f7fa);
    if (w->paint) w->paint(w, &cg, cw, ch);
    if (w->resizable && !w->maximized)
        for (int i = 0; i < 3; i++) g_fill(g, w->x + w->w - 6 - i * 4, w->y + w->h - 6, 2, 2, 0xffffff), g_fill(g, w->x + w->w - 6, w->y + w->h - 6 - i * 4, 2, 2, 0xffffff);
}

static void render(void) {
    gctx g = g_screen();
    if (de_solo) {
        g_fill(&g, 0, 0, scr_w, scr_h, 0xf5f7fa);
        win *f = wm_focused();
        for (int i = 0; i < nz; i++) if (!z[i]->minimized) draw_window(&g, z[i], z[i] == f || z[i] == solo_win);
        fb_present();
#ifdef SLOP_X11
        if (solo_win && solo_win->used && strcmp(shown_title, solo_win->title)) {
            kstrlcpy(shown_title, solo_win->title, sizeof shown_title);
            x11_title(shown_title);
        }
#endif
        dirty = 0;
        mouse_moved = 0;
        last_render = de_now();
        return;
    }
    if (wall.px) g_blit(&g, 0, 0, &wall);
    else g_fill(&g, 0, 0, scr_w, scr_h, 0x2f6fd6);
    for (int i = 0; i < NDESK; i++) {
        int x, y;
        desk_rect(i, &x, &y);
        int hov = in_rect(mx, my, x, y, 84, 84);
        if (sel_icon == i) g_blend(&g, x + 4, y, 76, 84, 0x2f7ff5, 130);
        else if (hov) g_blend(&g, x + 4, y, 76, 84, 0xffffff, 50);
        draw_icon(&g, desk[i].icon, x + 22, y + 6, 40);
        int tw = g_text_w(&font_ui_bold, desk[i].label);
        g_text(&g, &font_ui_bold, x + (84 - tw) / 2 + 1, y + 54, desk[i].label, 0x0b1a2e);
        g_text(&g, &font_ui_bold, x + (84 - tw) / 2, y + 53, desk[i].label, 0xffffff);
    }
    win *f = wm_focused();
    for (int i = 0; i < nz; i++) if (!z[i]->minimized) draw_window(&g, z[i], z[i] == f);
    draw_taskbar(&g);
    if (menu_open) draw_menu(&g);
    if (balloon_until && de_now() < balloon_until) draw_balloon(&g);
    fb_present();
    fb_cursor_draw(mx, my);
    dirty = 0;
    mouse_moved = 0;
    last_render = de_now();
}

/* ---------- input ---------- */
static int hover_of(int px, int py) {   /* a cheap "what's under the mouse" key, to know when to repaint */
    if (menu_open) { int h = menu_hit(px, py); if (h != -1) return 1000 + h; }
    if (!de_solo && py >= scr_h - TASKBAR_H) {
        if (px < START_W) return 2000;
        win *t = task_hit(px, py);
        return t ? 3000 + (int)(t - wins) : 2999;
    }
    for (int i = nz - 1; i >= 0; i--) {
        win *w = z[i];
        if (w->minimized || !in_rect(px, py, w->x, w->y, w->w, w->h)) continue;
        if (py < w->y + TITLE_H) {
            for (int b = 0; b < 3; b++) { int bx, by; tb_button_rect(w, b, &bx, &by); if (in_rect(px, py, bx, by, 26, 22)) return 4000 + i * 4 + b; }
            return 4999;
        }
        return 5000 + i;
    }
    if (de_solo) return 0;
    for (int i = 0; i < NDESK; i++) { int x, y; desk_rect(i, &x, &y); if (in_rect(px, py, x, y, 84, 84)) return 6000 + i; }
    return 0;
}
static win *client_win_at(int px, int py, int *cx, int *cy) {
    for (int i = nz - 1; i >= 0; i--) {
        win *w = z[i];
        if (w->minimized || !in_rect(px, py, w->x, w->y, w->w, w->h)) continue;
        int cw, ch;
        wm_client_size(w, &cw, &ch);
        *cx = px - w->x - BORDER; *cy = py - w->y - TITLE_H;
        if (*cx >= 0 && *cy >= 0 && *cx < cw && *cy < ch) return w;
        return 0;
    }
    return 0;
}
static void press(int btn) {
    if (balloon_until && de_now() < balloon_until && in_rect(mx, my, scr_w - 342, scr_h - TASKBAR_H - 110, 330, 96)) { balloon_until = 0; dirty = 1; return; }
    if (menu_open) {
        int h = menu_hit(mx, my);
        if (h >= 0) { menu_action(h); return; }
        if (h == -2) return;
        menu_open = 0; dirty = 1;
        if (my >= scr_h - TASKBAR_H && mx < START_W) return;
    }
    if (!de_solo && my >= scr_h - TASKBAR_H) {
        if (mx < START_W) { menu_open = 1; dirty = 1; return; }
        win *t = task_hit(mx, my);
        if (t) {
            if (t == wm_focused() && !t->minimized) t->minimized = 1;
            else wm_restore(t);
            dirty = 1;
        }
        return;
    }
    for (int i = nz - 1; i >= 0; i--) {
        win *w = z[i];
        if (w->minimized || !in_rect(mx, my, w->x, w->y, w->w, w->h)) continue;
        wm_focus(w);
        if (my < w->y + TITLE_H) {
            for (int b = 0; b < 3; b++) {
                if (b == 1 && !w->resizable) continue;
                int bx, by;
                tb_button_rect(w, b, &bx, &by);
                if (!in_rect(mx, my, bx, by, 26, 22)) continue;
                if (b == 0) w->minimized = 1;
                if (b == 1) toggle_max(w);
                if (b == 2) wm_close(w);
                dirty = 1;
                return;
            }
            uint32_t now = de_now();
            if (btn == 1 && now - last_click_t < 450 && last_click_icon == -100 - (int)(w - wins)) { toggle_max(w); last_click_t = 0; return; }
            last_click_t = now; last_click_icon = -100 - (int)(w - wins);
            if (!w->maximized) { drag = DRAG_MOVE; drag_win = w; drag_dx = mx - w->x; drag_dy = my - w->y; }
            return;
        }
        if (w->resizable && !w->maximized && in_rect(mx, my, w->x + w->w - 14, w->y + w->h - 14, 14, 14)) {
            drag = DRAG_SIZE; drag_win = w; drag_dx = w->x + w->w - mx; drag_dy = w->y + w->h - my;
            return;
        }
        int cx, cy;
        if (client_win_at(mx, my, &cx, &cy) == w && w->mouse) {
            w->mouse(w, cx, cy, btn, 1);
            drag = DRAG_CLIENT; drag_win = w; drag_btn = btn;
        }
        dirty = 1;
        return;
    }
    /* desktop */
    if (de_solo) return;
    for (int i = 0; i < NDESK; i++) {
        int x, y;
        desk_rect(i, &x, &y);
        if (!in_rect(mx, my, x, y, 84, 84)) continue;
        uint32_t now = de_now();
        if (last_click_icon == i && now - last_click_t < 450) { open_desk(i); last_click_t = 0; }
        else { last_click_icon = i; last_click_t = now; }
        sel_icon = i;
        dirty = 1;
        return;
    }
    sel_icon = -1;
    dirty = 1;
}
static void release(void) {
    if (drag == DRAG_CLIENT && drag_win && drag_win->used && drag_win->mouse) {
        int cx = mx - drag_win->x - BORDER, cy = my - drag_win->y - TITLE_H;
        drag_win->mouse(drag_win, cx, cy, drag_btn, 0);
        dirty = 1;
    }
    drag = DRAG_NONE;
    drag_win = 0;
}
void de_mouse(int dx, int dy, int buttons) {
    mx += dx; my += dy;
    if (mx < 0) mx = 0;
    if (my < 0) my = 0;
    if (mx >= scr_w) mx = scr_w - 1;
    if (my >= scr_h) my = scr_h - 1;
    if (dx || dy) mouse_moved = 1;
    int was = mbtn;
    mbtn = buttons;
    if (drag == DRAG_MOVE && drag_win) {
        drag_win->x = mx - drag_dx;
        drag_win->y = my - drag_dy;
        if (drag_win->y < 0) drag_win->y = 0;
        if (drag_win->y > scr_h - TASKBAR_H - TITLE_H) drag_win->y = scr_h - TASKBAR_H - TITLE_H;
        dirty = 1;
    } else if (drag == DRAG_SIZE && drag_win) {
        int nw = mx + drag_dx - drag_win->x, nh = my + drag_dy - drag_win->y;
        if (nw < drag_win->minw) nw = drag_win->minw;
        if (nh < drag_win->minh) nh = drag_win->minh;
        drag_win->w = nw; drag_win->h = nh;
        dirty = 1;
    } else if (drag == DRAG_CLIENT && drag_win && (dx || dy) && drag_win->mouse) {
        drag_win->mouse(drag_win, mx - drag_win->x - BORDER, my - drag_win->y - TITLE_H, drag_btn, -1);
        dirty = 1;
    }
    if ((buttons & 1) && !(was & 1)) press(1);
    if ((buttons & 2) && !(was & 2)) press(2);
    if (!(buttons & 3) && (was & 3)) release();
    /* hover tracking */
    int cx, cy;
    win *cw = client_win_at(mx, my, &cx, &cy);
    for (int i = 0; i < nz; i++) {
        win *w = z[i];
        int nx = w == cw ? cx : -1, ny = w == cw ? cy : -1;
        if (w->mx != nx || w->my != ny) { w->mx = nx; w->my = ny; if (w->paint && !term_is(w)) dirty = 1; }
    }
    int hk = hover_of(mx, my);
    if (hk != hover_key) { hover_key = hk; dirty = 1; }
}
void de_wheel(int dz) {
    int cx, cy;
    win *w = client_win_at(mx, my, &cx, &cy);
    if (w && w->wheel) { w->wheel(w, dz); dirty = 1; }
}
static void cycle_windows(void) {
    if (nz < 2) { if (nz) wm_restore(z[0]); return; }
    win *bottom = z[0];
    wm_restore(bottom);
}
int de_key(int c) {
    if (menu_open && c == 27) { menu_open = 0; dirty = 1; return 1; }
    win *f = wm_focused();
    if (!f || f->minimized) return 0;
    if (f->key) { f->key(f, c); dirty = 1; }
    return 1;
}
void de_term_changed(void) { dirty = 1; }
int de_blink(void) { return (de_now() / 530) % 2 == 0; }

/* ---------- lifecycle ---------- */
static int quit, quit_code;

/* In solo mode, every other app opens as its own process (and its own window
 * on the host desktop) instead of as a window inside this one. */
int solo_spawn(const char *app, const char *arg) {
    if (!de_solo || !solo_win) return 0;
    pid_t p = fork();
    if (p == 0) {
        setsid();
        execl(p_slopde, "slopde", "--app", app, arg, (char *)0);
        _exit(127);
    }
    return 1;
}
static void fit_solo(void) {
    if (!solo_win || !solo_win->used) return;
    /* the frame is off-screen: the host's window manager draws the real one */
    solo_win->x = -BORDER; solo_win->y = -TITLE_H;
    solo_win->w = scr_w + 2 * BORDER; solo_win->h = scr_h + TITLE_H + BORDER;
    solo_win->maximized = 1;
}
__attribute__((unused)) static void de_resize(int w, int h) {
    if (fb_resize(w, h)) return;
    scr_w = w; scr_h = h;
    if (!de_solo) { kfree(wall.px); wall.px = 0; make_wallpaper(); }
    int bottom = de_solo ? scr_h : scr_h - TASKBAR_H;
    for (int i = 0; i < MAXWIN; i++) {
        win *x = &wins[i];
        if (!x->used) continue;
        if (x == solo_win) continue;
        if (x->maximized) { x->x = 0; x->y = 0; x->w = scr_w; x->h = bottom; continue; }
        if (x->w > scr_w) x->w = scr_w;
        if (x->h > bottom) x->h = bottom;
        if (x->x + x->w > scr_w) x->x = scr_w - x->w;
        if (x->y + x->h > bottom) x->y = bottom - x->h;
        if (x->x < 0) x->x = 0;
        if (x->y < 0) x->y = 0;
    }
    fit_solo();
    if (mx >= scr_w) mx = scr_w - 1;
    if (my >= scr_h) my = scr_h - 1;
    dirty = 1;
}

/* draw an icon with real transparency: once on black, once on white */
static void icon_argb(int id, int size, uint32_t *out) {
    surface a = { size, size, kmalloc((size_t)size * size * 4) }, b = { size, size, kmalloc((size_t)size * size * 4) };
    gctx ga = { &a, 0, 0, 0, 0, size, size }, gb = { &b, 0, 0, 0, 0, size, size };
    g_fill(&ga, 0, 0, size, size, 0x000000);
    g_fill(&gb, 0, 0, size, size, 0xffffff);
    draw_icon(&ga, id, 0, 0, size);
    draw_icon(&gb, id, 0, 0, size);
    for (int i = 0; i < size * size; i++) {
        uint32_t k = a.px[i], w = b.px[i];
        int al = 255 - (int)(((w >> 8) & 255) - ((k >> 8) & 255));
        if (al < 0) al = 0;
        if (al > 255) al = 255;
        uint32_t px = 0;
        if (al) for (int sh = 0; sh <= 16; sh += 8) { int c = (int)((k >> sh) & 255) * 255 / al; px |= (uint32_t)(c > 255 ? 255 : c) << sh; }
        out[i] = (uint32_t)al << 24 | px;
    }
    kfree(a.px); kfree(b.px);
}
static int write_pam(const char *path, const uint32_t *px, int w, int h, int alpha) {
    FILE *f = fopen(path, "wb");
    if (!f) return 1;
    fprintf(f, "P7\nWIDTH %d\nHEIGHT %d\nDEPTH %d\nMAXVAL 255\nTUPLTYPE %s\nENDHDR\n", w, h, alpha ? 4 : 3, alpha ? "RGB_ALPHA" : "RGB");
    for (int i = 0; i < w * h; i++) {
        uint8_t b[4] = { (uint8_t)(px[i] >> 16), (uint8_t)(px[i] >> 8), (uint8_t)px[i], (uint8_t)(px[i] >> 24) };
        fwrite(b, 1, alpha ? 4 : 3, f);
    }
    return fclose(f) ? 1 : 0;
}

/* the apps `slopde --app NAME` can run on their own */
static const struct { const char *name; int icon; const char *title; } solo_apps[] = {
    { "terminal", IC_TERM, "Terminal" }, { "shell", IC_TERM, "Linux Shell" }, { "run", IC_TERM, "Terminal" },
    { "tasks", IC_TASKS, "Task Manager" }, { "store", IC_STORE, "Slop Store" }, { "files", IC_FILES, "My Slop" },
    { "pad", IC_PAD, "SlopPad" }, { "paint", IC_PAINT, "SlopPaint" }, { "mines", IC_MINES, "Slopsweeper" },
    { "about", IC_ABOUT, "About SlopOS" }, { "desktop", IC_LOGO, "SlopDE" },
};
#define NSOLO ((int)(sizeof solo_apps / sizeof solo_apps[0]))
static int solo_find(const char *n) { for (int i = 0; i < NSOLO; i++) if (!strcmp(solo_apps[i].name, n)) return i; return -1; }
__attribute__((unused)) static void solo_launch(int i, const char *arg) {
    switch (i) {
    case 0: app_terminal(); break;
    case 1: app_linux_shell(); break;
    case 2: term_inject(arg ? arg : "slopfetch"); break;
    case 3: app_tasks(); break;
    case 4: app_store(); break;
    case 5: app_files(arg ? arg : p_home); break;
    case 6: app_pad(arg); break;
    case 7: app_paint(); break;
    case 8: app_mines(); break;
    case 9: app_about(); break;
    }
}
static int de_usage(void) {
    dprintf(2, "usage: slopde                      the whole SlopDE desktop (full screen on SlopOS, a window elsewhere)\n"
               "       slopde --app NAME [ARG]     one app in its own window: ");
    for (int i = 0; i < NSOLO - 1; i++) dprintf(2, "%s%s", solo_apps[i].name, i < NSOLO - 2 ? " " : "\n");
    dprintf(2, "       slopde --render-icon NAME SIZE FILE.pam   (NAME: an app, or logo)\n"
               "       slopde --render-wallpaper W H FILE.pam\n");
    return 2;
}
static int de_render_cmd(int argc, char **argv) {
    if (!strcmp(argv[1], "--render-icon") && argc == 5) {
        int i = solo_find(argv[2]), size = atoi(argv[3]), logo = !strcmp(argv[2], "logo");
        if ((i < 0 && !logo) || size < 8 || size > 1024) return de_usage();
        uint32_t *px = kmalloc((size_t)size * size * 4);
        icon_argb(logo ? IC_LOGO : solo_apps[i].icon, size, px);
        return write_pam(argv[4], px, size, size, 1);
    }
    if (!strcmp(argv[1], "--render-wallpaper") && argc == 5) {
        int w = atoi(argv[2]), h = atoi(argv[3]);
        if (w < 320 || h < 240 || w > 8192 || h > 8192) return de_usage();
        scr_w = w; scr_h = h;
        make_wallpaper();
        return wall.px ? write_pam(argv[4], wall.px, w, h, 0) : 1;
    }
    return de_usage();
}
int de_start(void) {
    if (!fb_ok) return -1;
    if (de_active) return 0;
    scr_w = fb_w; scr_h = fb_h;
    if (!wall.px) make_wallpaper();
    mx = scr_w / 2; my = scr_h / 2;
    memset(wins, 0, sizeof wins);
    nz = 0;
    menu_open = 0;
    de_active = 1;
    win *t = app_terminal();
    if (t) { t->x = scr_w > t->w + 140 ? 130 : 0; t->y = 30; }
    balloon_until = de_now() + (use_x11 ? 6000 : 12000);
    dirty = 1;
    render();
    return 0;
}
void de_stop(void) {
    if (!de_active) return;
    for (int i = 0; i < MAXWIN; i++) if (wins[i].used) wm_close(&wins[i]);
    de_active = 0;
    nz = 0;
    fb_cursor_hide();
}
void de_logoff(void) { quit = 1; quit_code = 0; }
void de_poweroff(void) {
    if (slop_hosted) { de_logoff(); return; }     /* a guest on your desktop: just close SlopDE */
    gctx g = g_screen();
    g_fill(&g, 0, 0, scr_w, scr_h, 0x000000);
    g_text_center(&g, &font_ui_big, 0, scr_h / 2 - 20, scr_w, "It is now safe to turn off your computer.", 0xf29200);
    g_text_center(&g, &font_ui, 0, scr_h / 2 + 14, scr_w, "(the slop has been saved nowhere, as is tradition)", 0x9a6a20);
    fb_cursor_hide();
    fb_present();
    quit = 1; quit_code = 0;
    de_stop();
    if (!fork()) { execl("/sbin/poweroff", "poweroff", (char *)0); _exit(1); }
    for (;;) pause();
}

/* ---------- Linux: framebuffer, input devices, the event loop ---------- */
static int vt_fd = -1;
static int open_fb(void) {
    int fd = open("/dev/fb0", O_RDWR | O_CLOEXEC);
    if (fd < 0) return -1;
    struct fb_var_screeninfo v;
    struct fb_fix_screeninfo f;
    if (ioctl(fd, FBIOGET_VSCREENINFO, &v) || ioctl(fd, FBIOGET_FSCREENINFO, &f)) { close(fd); return -1; }
    void *p = mmap(0, f.smem_len, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (p == MAP_FAILED) { close(fd); return -1; }
    return fb_init(p, f.line_length, v.xres, v.yres, v.bits_per_pixel, (int)v.red.offset, (int)v.green.offset, (int)v.blue.offset);
}

#define MAXIN 16
static int in_fd[MAXIN], n_in;
static int in_abs[MAXIN][4];          /* min/max x, min/max y for absolute pointers */
static void open_inputs(void) {
    for (int i = 0; i < 32 && n_in < MAXIN; i++) {
        char p[32];
        ksnprintf(p, sizeof p, "/dev/input/event%d", i);
        int fd = open(p, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0) continue;
        ioctl(fd, EVIOCGRAB, 1);           /* ours now: keys don't leak into the text console underneath */
        struct input_absinfo ax, ay;
        if (!ioctl(fd, EVIOCGABS(ABS_X), &ax) && !ioctl(fd, EVIOCGABS(ABS_Y), &ay) && ax.maximum > ax.minimum) {
            in_abs[n_in][0] = ax.minimum; in_abs[n_in][1] = ax.maximum; in_abs[n_in][2] = ay.minimum; in_abs[n_in][3] = ay.maximum;
        }
        in_fd[n_in++] = fd;
    }
}

/* US keyboard; Linux key codes 1..57 are the PC scancodes */
static const char kc_lower[64] = {
    0, 27, '1','2','3','4','5','6','7','8','9','0','-','=','\b','\t',
    'q','w','e','r','t','y','u','i','o','p','[',']','\n', 0,
    'a','s','d','f','g','h','j','k','l',';','\'','`', 0, '\\',
    'z','x','c','v','b','n','m',',','.','/', 0, '*', 0, ' ',
};
static const char kc_upper[64] = {
    0, 27, '!','@','#','$','%','^','&','*','(',')','_','+','\b','\t',
    'Q','W','E','R','T','Y','U','I','O','P','{','}','\n', 0,
    'A','S','D','F','G','H','J','K','L',':','"','~', 0, '|',
    'Z','X','C','V','B','N','M','<','>','?', 0, '*', 0, ' ',
};
static int shift, ctrl, alt, caps, meta;
static void key_char(int code, int k);
static void key_event(int code, int value) {
    int down = value != 0;
    switch (code) {
    case KEY_LEFTSHIFT: case KEY_RIGHTSHIFT: shift = down; return;
    case KEY_LEFTCTRL: case KEY_RIGHTCTRL: ctrl = down; return;
    case KEY_LEFTALT: case KEY_RIGHTALT: alt = down; return;
    case KEY_LEFTMETA: case KEY_RIGHTMETA:
        if (!down && meta == 1 && !de_solo && !use_x11) { menu_open = !menu_open; dirty = 1; }   /* tap the Windows key: start menu */
        meta = down ? 1 : 0;
        return;
    case KEY_CAPSLOCK: if (value == 1) caps = !caps; return;
    }
    if (!down) return;
    if (meta) meta = 2;
    int k = -1;
    switch (code) {
    case KEY_UP: k = K_UP; break;       case KEY_DOWN: k = K_DOWN; break;
    case KEY_LEFT: k = K_LEFT; break;   case KEY_RIGHT: k = K_RIGHT; break;
    case KEY_HOME: k = K_HOME; break;   case KEY_END: k = K_END; break;
    case KEY_DELETE: k = K_DEL; break;
    case KEY_PAGEUP: k = shift ? K_PGUP + 0x100 : K_PGUP; break;
    case KEY_PAGEDOWN: k = shift ? K_PGDN + 0x100 : K_PGDN; break;
    case KEY_KPENTER: k = '\n'; break;  case KEY_KPSLASH: k = '/'; break;
    case KEY_KPMINUS: k = '-'; break;   case KEY_KPPLUS: k = '+'; break;
    default:
        if (code < 64) {
            char c = shift ? kc_upper[code] : kc_lower[code];
            if (caps && c >= 'a' && c <= 'z') c -= 32;
            else if (caps && c >= 'A' && c <= 'Z') c += 32;
            if (!c) return;
            k = (uint8_t)c;
        }
    }
    if (k < 0) return;
    key_char(code, k);
}
static void key_char(int code, int k) {
    if (meta) meta = 2;
    /* desktop shortcuts */
    if (alt && k == '\t') { cycle_windows(); return; }
    if (alt && code == KEY_F4) { win *f = wm_focused(); if (f) wm_close(f); return; }
    if (ctrl && alt && (k == 't' || k == 'T')) { app_terminal(); return; }
    if (ctrl && alt && (k == K_DEL || k == '\b')) { de_logoff(); return; }
    if (ctrl && k < 128 && ((k | 32) >= 'a' && (k | 32) <= 'z')) k = (k | 32) - 'a' + 1;
    else if (ctrl && (k == '[' || k == '\\' || k == ']')) k = k - '[' + 27;
    if (alt && k < 128) {                        /* Meta: ESC prefix, like every terminal */
        win *f = wm_focused();
        if (f && term_is(f) && f->key) f->key(f, 27);
    }
    if (!de_key(k) && k == 27) { menu_open = 0; dirty = 1; }
}
static int rel_dx, rel_dy, rel_wheel, btns, abs_x = -1, abs_y = -1;
static void input_ready(int idx) {
    struct input_event ev[64];
    for (;;) {
        ssize_t n = read(in_fd[idx], ev, sizeof ev);
        if (n <= 0) return;
        for (int i = 0; i < (int)(n / (ssize_t)sizeof ev[0]); i++) {
            struct input_event *e = &ev[i];
            if (e->type == EV_KEY) {
                if (e->code == BTN_LEFT || e->code == BTN_TOUCH) btns = e->value ? btns | 1 : btns & ~1;
                else if (e->code == BTN_RIGHT) btns = e->value ? btns | 2 : btns & ~2;
                else if (e->code == BTN_MIDDLE) btns = e->value ? btns | 4 : btns & ~4;
                else if (e->code < BTN_MISC) key_event(e->code, e->value);
            } else if (e->type == EV_REL) {
                if (e->code == REL_X) rel_dx += e->value;
                else if (e->code == REL_Y) rel_dy += e->value;
                else if (e->code == REL_WHEEL) rel_wheel += e->value;
            } else if (e->type == EV_ABS && in_abs[idx][1] > in_abs[idx][0]) {
                if (e->code == ABS_X) abs_x = (e->value - in_abs[idx][0]) * (scr_w - 1) / (in_abs[idx][1] - in_abs[idx][0]);
                if (e->code == ABS_Y) abs_y = (e->value - in_abs[idx][2]) * (scr_h - 1) / (in_abs[idx][3] - in_abs[idx][2]);
            } else if (e->type == EV_SYN && e->code == SYN_REPORT) {
                int dx = rel_dx, dy = rel_dy;
                if (abs_x >= 0) { dx += abs_x - mx; dy += abs_y - my; abs_x = abs_y = -1; }
                de_mouse(dx, dy, btns);
                if (rel_wheel) de_wheel(rel_wheel);
                rel_dx = rel_dy = rel_wheel = 0;
            }
        }
    }
}
static void on_signal(int sig) { (void)sig; quit = 1; quit_code = 0; }
static void reap(void) {
    int st;
    pid_t pid;
    while ((pid = waitpid(-1, &st, WNOHANG)) > 0)
        for (int i = 0; i < MAXWIN; i++) if (wins[i].used && term_is(&wins[i]) && term_reaped(&wins[i], pid, st)) { dirty = 1; break; }
}
#ifdef SLOP_X11
static int xbtn;
static void x_key(int code, int down, int ch) {
    if (code < 0) { shift = ctrl = alt = meta = 0; return; }
    switch (code) {
    case KEY_LEFTSHIFT: case KEY_RIGHTSHIFT: case KEY_LEFTCTRL: case KEY_RIGHTCTRL:
    case KEY_LEFTALT: case KEY_RIGHTALT: case KEY_LEFTMETA: case KEY_RIGHTMETA:
        key_event(code, down); return;
    case KEY_CAPSLOCK: return;                     /* X already applied it to ch */
    }
    if (ch) key_char(code, ch);
    else if (down && code >= KEY_CAPSLOCK) key_event(code, 1);   /* arrows, PgUp, Home, F-keys... */
}
static void x_motion(int x, int y) { de_mouse(x - mx, y - my, xbtn); }
static void x_button(int x, int y, int bit, int down) { xbtn = down ? xbtn | bit : xbtn & ~bit; de_mouse(x - mx, y - my, xbtn); }
static void x_wheel(int dz) { de_wheel(dz); }
static void x_resize(int w, int h) { de_resize(w, h); }
static void x_expose(void) { dirty = 1; }
static void x_close(void) { quit = 1; quit_code = 0; }
static const x11_handlers xh = { x_key, x_motion, x_button, x_wheel, x_resize, x_expose, x_close };

static int open_x11(const char *app, const char *arg) {
    int si = app ? solo_find(app) : -1;
    if (app && si < 0) return de_usage();
    if (si == NSOLO - 1) si = -1, app = 0;           /* --app desktop: the whole thing */
    int w = 1024, h = 768;
    char cls[48];
    const char *title = "SlopDE";
    int icon = IC_LOGO;
    kstrlcpy(cls, "SlopDE", sizeof cls);
    if (app) {
        /* open the app first, against a big scratch screen, to learn the size it wants */
        if (fb_resize(1600, 1200)) return 1;
        fb_ok = 1; scr_w = 1600; scr_h = 1200 + TASKBAR_H;
        de_solo = 1; de_active = 1;
        setenv("SLOPDE", "app", 1);                 /* programs in our terminals: "you're in a host desktop" */
        solo_launch(si, arg);
        if (!nz) { dprintf(2, "slopde: %s didn't open\n", app); return 1; }
        solo_win = z[nz - 1];
        wm_client_size(solo_win, &w, &h);
        title = solo_win->title;
        icon = solo_apps[si].icon;
        ksnprintf(cls, sizeof cls, "slop-%s", app);
    }
    uint32_t ic[48 * 48];
    icon_argb(icon, 48, ic);
    if (x11_open(w, h, title, cls, ic, 48)) { dprintf(2, "slopde: can't open the X display %s (need a 24-bit TrueColor screen)\n", getenv("DISPLAY")); return 1; }
    kstrlcpy(shown_title, title, sizeof shown_title);
    x11_size(&w, &h);
    if (de_solo) { de_resize(w, h); mx = my = -1; }
    else { scr_w = w; scr_h = h; }
    return 0;
}
#endif

int de_main(int argc, char **argv) {
    const char *app = 0, *arg = 0;
    if (argc > 1 && !strncmp(argv[1], "--render-", 9)) return de_render_cmd(argc, argv);
    if (argc > 1 && !strcmp(argv[1], "--app")) { if (argc < 3) return de_usage(); app = argv[2]; arg = argc > 3 ? argv[3] : 0; }
    else if (argc > 1 && strcmp(argv[1], "--window")) return de_usage();
#ifdef SLOP_X11
    use_x11 = getenv("DISPLAY") && *getenv("DISPLAY") && (slop_hosted || app || access("/dev/fb0", W_OK));
#endif
    (void)arg;
    if (app && !use_x11) { dprintf(2, "slopde: --app needs an X11 display ($DISPLAY)\n"); return 1; }
    signal(SIGPIPE, SIG_IGN);
    signal(SIGINT, on_signal); signal(SIGTERM, on_signal); signal(SIGHUP, on_signal);
    setenv("SLOPDE", "1", 1);
    if (chdir(p_home)) {}
    fs_init();
    if (use_x11) {
#ifdef SLOP_X11
        int r = open_x11(app, arg);
        if (r) return r;
#endif
    } else {
        if (open_fb()) { dprintf(2, "slopde: no usable framebuffer (/dev/fb0)%s\n", slop_hosted ? " and no X display" : ""); return 1; }
        vt_fd = open("/dev/tty0", O_RDWR | O_CLOEXEC);
        if (vt_fd >= 0) ioctl(vt_fd, KDSETMODE, KD_GRAPHICS);
        open_inputs();
    }
    if (!de_solo) de_start();
    else { dirty = 1; render(); }
    struct pollfd pf[MAXIN + MAXWIN + 1];
    win *pw[MAXIN + MAXWIN + 1];
    uint32_t last_blink_slot = 0;
    int announced = slop_hosted;
    while (!quit) {
#ifdef SLOP_X11
        if (use_x11) { x11_pump(&xh); x11_flush(); }
#endif
        if (de_solo && (!solo_win || !solo_win->used)) break;   /* the app was closed */
        int n = 0;
        for (int i = 0; i < n_in; i++) { pf[n].fd = in_fd[i]; pf[n].events = POLLIN; pw[n] = 0; n++; }
        int xi = -1;
#ifdef SLOP_X11
        if (use_x11) { xi = n; pf[n].fd = x11_fd(); pf[n].events = POLLIN; pw[n] = 0; n++; }
#endif
        for (int i = 0; i < MAXWIN; i++)
            if (wins[i].used && term_is(&wins[i]) && term_fd(&wins[i]) >= 0) { pf[n].fd = term_fd(&wins[i]); pf[n].events = POLLIN; pw[n] = &wins[i]; n++; }
        uint32_t now = de_now();
        int timeout = dirty ? (int)(now - last_render >= 16 ? 0 : 16 - (now - last_render)) : 250;
        if (poll(pf, (nfds_t)n, timeout) > 0) {
            for (int i = 0; i < n; i++) {
                if (!pf[i].revents || i == xi) continue;
                if (i < n_in) input_ready(i);
                else if (pw[i]->used && term_io(pw[i])) dirty = 1;
            }
        }
        reap();
        now = de_now();
        /* the blinking cursor of the focused terminal, the clock, the balloon */
        win *f = wm_focused();
        uint32_t slot = now / 530;
        if (f && term_is(f) && !f->minimized && slot != last_blink_slot) { last_blink_slot = slot; dirty = 1; }
        if (balloon_until && now >= balloon_until) { balloon_until = 0; dirty = 1; }
        if (!de_solo && now - last_render > 2000) { rtc_time t; rtc_read(&t); if (t.min != last_min) dirty = 1; }
        if (de_solo && now - last_render > 2000) dirty = 1;     /* e.g. the Store notices installs done by other windows */
        if (app_tick()) dirty = 1;
        if (dirty && now - last_render >= 16) {
            render();
            if (!announced) {   /* tell the serial console (tests, the web demo) that the desktop is drawn */
                announced = 1;
                int c = open("/dev/console", O_WRONLY | O_NOCTTY | O_CLOEXEC);
                if (c >= 0) { dprintf(c, "\r\nSlopDE: desktop is up (%dx%d)\r\n", scr_w, scr_h); close(c); }
            }
        } else if (mouse_moved && !dirty) { fb_cursor_draw(mx, my); mouse_moved = 0; }
    }
    de_stop();
    reap();
    if (use_x11) return quit_code;
    gctx g = g_screen();
    g_fill(&g, 0, 0, scr_w, scr_h, 0);
    fb_present();
    if (vt_fd >= 0) ioctl(vt_fd, KDSETMODE, KD_TEXT);
    for (int i = 0; i < n_in; i++) { ioctl(in_fd[i], EVIOCGRAB, 0); close(in_fd[i]); }
    return quit_code;
}

/* ---------- message boxes ---------- */
typedef struct { char text[256]; } msg_st;
static void msg_paint(win *w, const gctx *g, int cw, int ch) {
    msg_st *m = w->st;
    draw_icon(g, IC_INFO, 18, 18, 32);
    int y = 20;
    const char *s = m->text;
    while (*s) {
        const char *e = s;
        while (*e && *e != '\n') e++;
        g_text_n(g, &font_ui, 64, y, s, (int)(e - s), 0x1d2733);
        y += 19;
        s = *e ? e + 1 : e;
    }
    int hov = in_rect(w->mx, w->my, cw - 102, ch - 44, 88, 30);
    ui_button(g, cw - 102, ch - 44, 88, 30, "OK", BTN_BLUE, hov);
}
static void msg_mouse(win *w, int x, int y, int btn, int down) {
    int cw, ch;
    wm_client_size(w, &cw, &ch);
    if (down == 1 && btn == 1 && in_rect(x, y, cw - 102, ch - 44, 88, 30)) wm_close(w);
}
static void msg_key(win *w, int k) { if (k == '\n' || k == 27 || k == ' ') wm_close(w); }
void msgbox(const char *title, const char *text) {
    int lines = 1;
    for (const char *s = text; *s; s++) lines += *s == '\n';
    win *w = wm_open(title, IC_INFO, 400, 90 + lines * 19);
    if (!w) return;
    msg_st *m = kcalloc(sizeof *m);
    if (!m) { wm_close(w); return; }
    kstrlcpy(m->text, text, sizeof m->text);
    w->st = m;
    w->resizable = 0;
    w->paint = msg_paint; w->mouse = msg_mouse; w->key = msg_key;
}
