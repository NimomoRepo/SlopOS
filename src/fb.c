/* SlopOS framebuffer: a back buffer, software drawing, and a mouse cursor. */
#include "fb.h"
#include "lib.h"

int fb_ok, fb_w, fb_h;
static uint8_t *hw;
static uint32_t hw_pitch, hw_bpp;
static int rp, gp, bp, native;
static surface back;
static fb_presenter presenter;     /* set when the "screen" is an X11 window instead of /dev/fb0 */

void fb_set_presenter(fb_presenter p) { presenter = p; }
int fb_resize(int w, int h) {      /* the back buffer only: for windowed backends */
    if (w < 64 || h < 64 || w > 8192 || h > 8192) return -1;
    uint32_t *px = kmalloc((size_t)w * h * 4);
    if (!px) return -1;
    kfree(back.px);
    back.px = px; back.w = w; back.h = h;
    fb_w = w; fb_h = h;
    memset32(back.px, 0, (size_t)w * h);
    return 0;
}

int fb_init(void *addr, uint32_t pitch, uint32_t w, uint32_t h, uint32_t bpp, int rpos, int gpos, int bpos) {
    if ((bpp != 32 && bpp != 24) || w < 640 || h < 480 || w > 4096 || h > 4096) return -1;
    back.px = kmalloc(w * h * 4);
    if (!back.px) return -1;
    back.w = (int)w; back.h = (int)h;
    hw = addr; hw_pitch = pitch; hw_bpp = bpp;
    rp = rpos; gp = gpos; bp = bpos;
    native = bpp == 32 && rp == 16 && gp == 8 && bp == 0;
    fb_w = (int)w; fb_h = (int)h; fb_ok = 1;
    memset32(back.px, 0, w * h);
    return 0;
}
surface *fb_back(void) { return &back; }

static inline uint32_t to_hw(uint32_t c) {
    return ((c >> 16 & 255) << rp) | ((c >> 8 & 255) << gp) | ((c & 255) << bp);
}
static void hw_row(int x, int y, const uint32_t *src, int n) {
    uint8_t *d = hw + (uint32_t)y * hw_pitch;
    if (native) { memcpy(d + x * 4, src, (size_t)n * 4); return; }
    if (hw_bpp == 32) { uint32_t *p = (uint32_t *)d + x; for (int i = 0; i < n; i++) p[i] = to_hw(src[i]); return; }
    d += x * 3;
    for (int i = 0; i < n; i++) { uint32_t v = to_hw(src[i]); d[0] = (uint8_t)v; d[1] = (uint8_t)(v >> 8); d[2] = (uint8_t)(v >> 16); d += 3; }
}

/* ---------- cursor (drawn straight onto the hardware framebuffer) ---------- */
static const char *cursor_img[] = {
    "X",           "XX",          "X.X",         "X..X",        "X...X",       "X....X",
    "X.....X",     "X......X",    "X.......X",   "X........X",  "X.........X", "X..........X",
    "X......XXXXX","X...X..X",    "X..XX..X",    "X.X  X..X",   "XX   X..X",   "X     X..X",
    "      X..X",  "       XX",
};
#define CUR_H 20
#define CUR_W 12
static int cur_x = -1, cur_y = -1;
void fb_cursor_hide(void) {
    if (presenter || cur_x < 0) return;
    fb_present_rect(cur_x, cur_y, CUR_W, CUR_H);
    cur_x = -1;
}
void fb_cursor_draw(int x, int y) {
    if (!fb_ok || presenter) return;     /* in a window, the host draws the pointer */
    fb_cursor_hide();
    cur_x = x; cur_y = y;
    for (int r = 0; r < CUR_H; r++) {
        const char *s = cursor_img[r];
        for (int c = 0; s[c]; c++) {
            if (s[c] == ' ') continue;
            int px = x + c, py = y + r;
            if (px < 0 || py < 0 || px >= fb_w || py >= fb_h) continue;
            uint32_t col = s[c] == 'X' ? 0x101010 : 0xffffff;
            hw_row(px, py, &col, 1);
        }
    }
}
void fb_present_rect(int x, int y, int w, int h) {
    if (!fb_ok) return;
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > fb_w) w = fb_w - x;
    if (y + h > fb_h) h = fb_h - y;
    if (w <= 0 || h <= 0) return;
    if (presenter) { presenter(back.px, back.w, x, y, w, h); return; }
    for (int r = y; r < y + h; r++) hw_row(x, r, back.px + r * back.w + x, w);
}
void fb_present(void) {
    int cx = cur_x, cy = cur_y;
    fb_present_rect(0, 0, fb_w, fb_h);
    if (cx >= 0) { cur_x = -1; fb_cursor_draw(cx, cy); }
}

/* ---------- drawing ---------- */
gctx g_screen(void) { gctx g = { &back, 0, 0, 0, 0, back.w, back.h }; return g; }
gctx g_sub(const gctx *g, int x, int y, int w, int h) {
    gctx n = *g;
    n.ox = g->ox + x; n.oy = g->oy + y;
    if (n.ox > n.x0) n.x0 = n.ox;
    if (n.oy > n.y0) n.y0 = n.oy;
    if (n.ox + w < n.x1) n.x1 = n.ox + w;
    if (n.oy + h < n.y1) n.y1 = n.oy + h;
    return n;
}
uint32_t g_mix(uint32_t a, uint32_t b, int al) {
    if (al >= 255) return b;
    if (al <= 0) return a;
    uint32_t rb = ((a & 0xff00ff) * (uint32_t)(255 - al) + (b & 0xff00ff) * (uint32_t)al) >> 8;
    uint32_t gg = ((a & 0x00ff00) * (uint32_t)(255 - al) + (b & 0x00ff00) * (uint32_t)al) >> 8;
    return (rb & 0xff00ff) | (gg & 0x00ff00);
}
/* clip a rect in local coords to absolute; returns 0 if empty */
static int clip(const gctx *g, int *x, int *y, int *w, int *h) {
    int ax = *x + g->ox, ay = *y + g->oy, bx = ax + *w, by = ay + *h;
    if (ax < g->x0) ax = g->x0;
    if (ay < g->y0) ay = g->y0;
    if (bx > g->x1) bx = g->x1;
    if (by > g->y1) by = g->y1;
    if (bx <= ax || by <= ay) return 0;
    *x = ax; *y = ay; *w = bx - ax; *h = by - ay;
    return 1;
}
void g_put(const gctx *g, int x, int y, uint32_t c) {
    x += g->ox; y += g->oy;
    if (x < g->x0 || y < g->y0 || x >= g->x1 || y >= g->y1) return;
    g->s->px[y * g->s->w + x] = c;
}
static inline void blend_px(const gctx *g, int x, int y, uint32_t c, int a) {
    x += g->ox; y += g->oy;
    if (x < g->x0 || y < g->y0 || x >= g->x1 || y >= g->y1) return;
    uint32_t *p = &g->s->px[y * g->s->w + x];
    *p = g_mix(*p, c, a);
}
void g_fill(const gctx *g, int x, int y, int w, int h, uint32_t c) {
    if (!clip(g, &x, &y, &w, &h)) return;
    for (int r = y; r < y + h; r++) memset32(g->s->px + r * g->s->w + x, c, (size_t)w);
}
void g_blend(const gctx *g, int x, int y, int w, int h, uint32_t c, int a) {
    if (!clip(g, &x, &y, &w, &h)) return;
    for (int r = y; r < y + h; r++) {
        uint32_t *p = g->s->px + r * g->s->w + x;
        for (int i = 0; i < w; i++) p[i] = g_mix(p[i], c, a);
    }
}
void g_vgrad(const gctx *g, int x, int y, int w, int h, uint32_t top, uint32_t bot) {
    for (int r = 0; r < h; r++) g_fill(g, x, y + r, w, 1, g_mix(top, bot, h > 1 ? r * 255 / (h - 1) : 0));
}
void g_hgrad(const gctx *g, int x, int y, int w, int h, uint32_t l, uint32_t rr) {
    for (int c = 0; c < w; c++) g_fill(g, x + c, y, 1, h, g_mix(l, rr, w > 1 ? c * 255 / (w - 1) : 0));
}
/* coverage (0..255) of pixel (px,py) inside a rounded rect corner circle */
static int corner_cov(int px, int py, int x, int y, int w, int h, int r) {
    float cx, cy;
    if (px < x + r) cx = (float)(x + r); else if (px >= x + w - r) cx = (float)(x + w - r); else return 255;
    if (py < y + r) cy = (float)(y + r); else if (py >= y + h - r) cy = (float)(y + h - r); else return 255;
    float dx = (float)px + 0.5f - cx, dy = (float)py + 0.5f - cy;
    float d = fsqrt(dx * dx + dy * dy);
    float cov = (float)r - d + 0.5f;
    if (cov <= 0) return 0;
    if (cov >= 1) return 255;
    return (int)(cov * 255);
}
static void rrect_rows(const gctx *g, int x, int y, int w, int h, int r, uint32_t top, uint32_t bot, int grad, int top_only) {
    if (r * 2 > w) r = w / 2;
    if (r * 2 > h) r = h / 2;
    for (int row = 0; row < h; row++) {
        uint32_t c = grad ? g_mix(top, bot, h > 1 ? row * 255 / (h - 1) : 0) : top;
        int py = y + row;
        int in_corner = row < r || (!top_only && row >= h - r);
        if (!in_corner) { g_fill(g, x, py, w, 1, c); continue; }
        int hh = top_only ? h + r : h;   /* pretend the rect continues downwards */
        for (int i = 0; i < r; i++) {
            int a = corner_cov(x + i, py, x, y, w, hh, r);
            if (a) blend_px(g, x + i, py, c, a);
            a = corner_cov(x + w - 1 - i, py, x, y, w, hh, r);
            if (a) blend_px(g, x + w - 1 - i, py, c, a);
        }
        g_fill(g, x + r, py, w - 2 * r, 1, c);
    }
}
void g_rrect(const gctx *g, int x, int y, int w, int h, int r, uint32_t c) { rrect_rows(g, x, y, w, h, r, c, c, 0, 0); }
void g_rrect_grad(const gctx *g, int x, int y, int w, int h, int r, uint32_t t, uint32_t b, int top_only) { rrect_rows(g, x, y, w, h, r, t, b, 1, top_only); }
void g_rect_line(const gctx *g, int x, int y, int w, int h, uint32_t c) {
    g_fill(g, x, y, w, 1, c); g_fill(g, x, y + h - 1, w, 1, c);
    g_fill(g, x, y, 1, h, c); g_fill(g, x + w - 1, y, 1, h, c);
}
void g_rrect_line(const gctx *g, int x, int y, int w, int h, int r, uint32_t c) {
    if (r < 1) { g_rect_line(g, x, y, w, h, c); return; }
    g_fill(g, x + r, y, w - 2 * r, 1, c); g_fill(g, x + r, y + h - 1, w - 2 * r, 1, c);
    g_fill(g, x, y + r, 1, h - 2 * r, c); g_fill(g, x + w - 1, y + r, 1, h - 2 * r, c);
    for (int py = 0; py < r; py++)
        for (int px = 0; px < r; px++) {
            float dx = (float)px + 0.5f - (float)r, dy = (float)py + 0.5f - (float)r;
            float d = fsqrt(dx * dx + dy * dy);
            float cov = 1.0f - (d > (float)r - 0.5f ? d - ((float)r - 0.5f) : ((float)r - 0.5f) - d);
            if (cov <= 0) continue;
            int a = (int)(cov * 255);
            blend_px(g, x + px, y + py, c, a);
            blend_px(g, x + w - 1 - px, y + py, c, a);
            blend_px(g, x + px, y + h - 1 - py, c, a);
            blend_px(g, x + w - 1 - px, y + h - 1 - py, c, a);
        }
}
void g_circle(const gctx *g, int cx, int cy, int r, uint32_t c) {
    for (int py = -r - 1; py <= r; py++)
        for (int px = -r - 1; px <= r; px++) {
            float dx = (float)px + 0.5f, dy = (float)py + 0.5f;
            float cov = (float)r - fsqrt(dx * dx + dy * dy) + 0.5f;
            if (cov <= 0) continue;
            blend_px(g, cx + px, cy + py, c, cov >= 1 ? 255 : (int)(cov * 255));
        }
}
void g_shadow(const gctx *g, int x, int y, int w, int h, int r, int size, int strength) {
    (void)r;
    int off = size / 2;                      /* light comes from above: shadow sits lower */
    for (int i = 1; i <= size; i++) {
        int a = strength * (size - i + 1) * (size - i + 1) / (size * size * 3);
        if (a < 1) continue;
        int xx = x - i, yy = y - i + off, ww = w + 2 * i, hh = h + 2 * i;
        g_blend(g, xx, yy + hh - 1, ww, 1, 0, a);              /* bottom */
        g_blend(g, xx, yy + i, 1, hh - 1 - i, 0, a);           /* left */
        g_blend(g, xx + ww - 1, yy + i, 1, hh - 1 - i, 0, a);  /* right */
        if (yy < y) continue;
        g_blend(g, xx, yy, ww, 1, 0, a);                       /* top, only below the window's top edge */
    }
}
void g_line(const gctx *g, int x0, int y0, int x1, int y1, int t, uint32_t c) {
    int dx = x1 > x0 ? x1 - x0 : x0 - x1, sx = x0 < x1 ? 1 : -1;
    int dy = -(y1 > y0 ? y1 - y0 : y0 - y1), sy = y0 < y1 ? 1 : -1;
    int err = dx + dy;
    for (;;) {
        if (t <= 1) g_put(g, x0, y0, c);
        else g_circle(g, x0, y0, t / 2, c);
        if (x0 == x1 && y0 == y1) break;
        int e2 = 2 * err;
        if (e2 >= dy) { err += dy; x0 += sx; }
        if (e2 <= dx) { err += dx; y0 += sy; }
    }
}
void g_blit(const gctx *g, int x, int y, const surface *src) {
    int w = src->w, h = src->h, ax = x, ay = y;
    if (!clip(g, &ax, &ay, &w, &h)) return;
    int sx = ax - (x + g->ox), sy = ay - (y + g->oy);
    for (int r = 0; r < h; r++)
        memcpy(g->s->px + (ay + r) * g->s->w + ax, src->px + (sy + r) * src->w + sx, (size_t)w * 4);
}

/* ---------- text ---------- */
static int glyph(const gctx *g, const ui_font *f, int x16, int y, unsigned char ch, uint32_t c) {
    if (ch < 32 || ch > 126) ch = '?';
    const ui_glyph *gl = &f->g[ch - 32];
    int px = (x16 + 8) >> 4;
    const uint8_t *d = f->data + gl->off;
    int base = y + f->ascent;
    for (int r = 0; r < gl->h; r++)
        for (int i = 0; i < gl->w; i++) {
            int a = d[r * gl->w + i];
            if (a) blend_px(g, px + gl->xoff + i, base + gl->yoff + r, c, a);
        }
    return gl->adv16;
}
int g_text_n(const gctx *g, const ui_font *f, int x, int y, const char *s, int n, uint32_t c) {
    int x16 = x << 4;
    for (int i = 0; i < n && s[i]; i++) x16 += glyph(g, f, x16, y, (unsigned char)s[i], c);
    return ((x16 + 8) >> 4) - x;
}
int g_text(const gctx *g, const ui_font *f, int x, int y, const char *s, uint32_t c) { return g_text_n(g, f, x, y, s, 1 << 30, c); }
int g_text_wn(const ui_font *f, const char *s, int n) {
    int w = 0;
    for (int i = 0; i < n && s[i]; i++) {
        unsigned char ch = (unsigned char)s[i];
        if (ch < 32 || ch > 126) ch = '?';
        w += f->g[ch - 32].adv16;
    }
    return (w + 8) >> 4;
}
int g_text_w(const ui_font *f, const char *s) { return g_text_wn(f, s, 1 << 30); }
void g_text_center(const gctx *g, const ui_font *f, int x, int y, int w, const char *s, uint32_t c) {
    g_text(g, f, x + (w - g_text_w(f, s)) / 2, y, s, c);
}
void g_text_fit(const gctx *g, const ui_font *f, int x, int y, int maxw, const char *s, uint32_t c) {
    int n = (int)strlen(s);
    if (g_text_w(f, s) <= maxw) { g_text(g, f, x, y, s, c); return; }
    int dots = g_text_w(f, "...");
    while (n > 0 && g_text_wn(f, s, n) + dots > maxw) n--;
    int w = g_text_n(g, f, x, y, s, n, c);
    g_text(g, f, x + w, y, "...", c);
}
void g_mono(const gctx *g, int x, int y, unsigned char ch, uint32_t fg, uint32_t bg) {
    int ax = x + g->ox, ay = y + g->oy;
    if (ax >= g->x0 && ay >= g->y0 && ax + 8 <= g->x1 && ay + 16 <= g->y1) {
        const uint8_t *gl = font_mono_8x16[ch];
        for (int r = 0; r < 16; r++) {
            uint32_t *p = g->s->px + (ay + r) * g->s->w + ax;
            uint8_t bits = gl[r];
            for (int i = 0; i < 8; i++) p[i] = (bits & (0x80 >> i)) ? fg : bg;
        }
        return;
    }
    for (int r = 0; r < 16; r++)
        for (int i = 0; i < 8; i++) g_put(g, x + i, y + r, (font_mono_8x16[ch][r] & (0x80 >> i)) ? fg : bg);
}
