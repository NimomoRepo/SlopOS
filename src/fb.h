#pragma once
#include <stdint.h>
#include <stddef.h>
#include "fonts.h"

/* 0x00RRGGBB everywhere */
typedef struct { int w, h; uint32_t *px; } surface;
/* drawing context: origin offset + clip rectangle (in surface coordinates) */
typedef struct { surface *s; int ox, oy, x0, y0, x1, y1; } gctx;

extern int fb_ok, fb_w, fb_h;

int fb_init(void *addr, uint32_t pitch, uint32_t w, uint32_t h, uint32_t bpp,
            int rpos, int gpos, int bpos);
/* windowed backends (X11): the back buffer is pushed by a callback, not copied to hardware */
typedef void (*fb_presenter)(const uint32_t *px, int stride, int x, int y, int w, int h);
void fb_set_presenter(fb_presenter p);
int fb_resize(int w, int h);
surface *fb_back(void);
void fb_present(void);
void fb_present_rect(int x, int y, int w, int h);
void fb_cursor_draw(int x, int y);          /* straight onto the screen */
void fb_cursor_hide(void);

gctx g_screen(void);
gctx g_sub(const gctx *g, int x, int y, int w, int h);   /* child context, clipped */
uint32_t g_mix(uint32_t a, uint32_t b, int alpha);        /* alpha of b over a, 0..255 */
void g_fill(const gctx *g, int x, int y, int w, int h, uint32_t c);
void g_blend(const gctx *g, int x, int y, int w, int h, uint32_t c, int alpha);
void g_vgrad(const gctx *g, int x, int y, int w, int h, uint32_t top, uint32_t bot);
void g_hgrad(const gctx *g, int x, int y, int w, int h, uint32_t left, uint32_t right);
void g_rrect(const gctx *g, int x, int y, int w, int h, int r, uint32_t c);
void g_rrect_grad(const gctx *g, int x, int y, int w, int h, int r, uint32_t top, uint32_t bot, int top_only);
void g_rrect_line(const gctx *g, int x, int y, int w, int h, int r, uint32_t c);
void g_rect_line(const gctx *g, int x, int y, int w, int h, uint32_t c);
void g_circle(const gctx *g, int cx, int cy, int r, uint32_t c);
void g_shadow(const gctx *g, int x, int y, int w, int h, int r, int size, int strength);
void g_line(const gctx *g, int x0, int y0, int x1, int y1, int thick, uint32_t c);
void g_put(const gctx *g, int x, int y, uint32_t c);
void g_blit(const gctx *g, int x, int y, const surface *src);

int g_text(const gctx *g, const ui_font *f, int x, int y, const char *s, uint32_t c); /* y = top */
int g_text_n(const gctx *g, const ui_font *f, int x, int y, const char *s, int n, uint32_t c);
int g_text_w(const ui_font *f, const char *s);
int g_text_wn(const ui_font *f, const char *s, int n);
void g_text_center(const gctx *g, const ui_font *f, int x, int y, int w, const char *s, uint32_t c);
void g_text_fit(const gctx *g, const ui_font *f, int x, int y, int maxw, const char *s, uint32_t c);
void g_mono(const gctx *g, int x, int y, unsigned char ch, uint32_t fg, uint32_t bg);
