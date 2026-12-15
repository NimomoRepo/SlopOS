#pragma once
#include "fb.h"
#include "fs.h"

#define TITLE_H   30
#define BORDER    3
#define TASKBAR_H 42

enum { IC_TERM, IC_FILES, IC_STORE, IC_PAD, IC_PAINT, IC_MINES, IC_ABOUT, IC_BIN, IC_FOLDER,
       IC_FILE, IC_SLOP, IC_POWER, IC_LOGOFF, IC_DOC, IC_PKG, IC_LOGO, IC_INFO, IC_PROG, IC_TASKS };

typedef struct win win;
struct win {
    int used, x, y, w, h;
    int minimized, maximized, rx, ry, rw, rh;
    int resizable, minw, minh;
    char title[64];
    int icon;
    int mx, my;                 /* mouse in client coords, or -1 */
    void (*paint)(win *, const gctx *, int cw, int ch);
    void (*mouse)(win *, int x, int y, int btn, int down);  /* btn: 1 left 2 right; down 1/0, -1 = drag */
    void (*key)(win *, int k);
    void (*wheel)(win *, int dz);
    void (*closed)(win *);
    void *st;
};

extern int scr_w, scr_h;
extern int de_solo;                 /* `slopde --app`: one app in its own host window */
int solo_spawn(const char *app, const char *arg);   /* in solo mode: open that app as its own process; 1 if it did */

win *wm_open(const char *title, int icon, int cw, int ch);
void wm_close(win *w);
void wm_focus(win *w);
void wm_restore(win *w);
win *wm_focused(void);
void wm_client_size(win *w, int *cw, int *ch);
void de_dirty(void);
void de_logoff(void);
void de_poweroff(void);

void draw_icon(const gctx *g, int id, int x, int y, int size);
int in_rect(int px, int py, int x, int y, int w, int h);
enum { BTN_NORMAL, BTN_GREEN, BTN_BLUE, BTN_RED, BTN_FLAT };
void ui_button(const gctx *g, int x, int y, int w, int h, const char *label, int style, int hover);
void ui_scrollbar(const gctx *g, int x, int y, int h, int content, int view, int scroll);
int ui_scrollbar_click(int py, int y, int h, int content, int view, int scroll);
void ui_field(const gctx *g, int x, int y, int w, int h, const char *text, int focused);

void term_inject(const char *cmd);            /* run a slopsh command line in a new Terminal window */
win *term_run(const char *title, const char *cmdline);
int term_is(win *w);
int term_fd(win *w);
int term_io(win *w);
int term_reaped(win *w, int pid, int status);
int de_blink(void);
int app_tick(void);                            /* periodic work for apps; 1 = repaint */
void msgbox(const char *title, const char *text);
uint32_t de_now(void);

win *app_terminal(void);
win *app_linux_shell(void);
void app_tasks(void);
void app_files(const char *path);
void app_pad(const char *path);
void app_store(void);
void app_paint(void);
void app_mines(void);
void app_about(void);
