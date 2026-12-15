/* SlopDE on someone else's desktop: an X11 window instead of /dev/fb0.
 * Only built into the hosted (.deb) binary, with SLOP_X11. The window shows
 * SlopDE's back buffer; keyboard and mouse events are handed to the same
 * code that reads evdev on SlopOS. Under Cinnamon (or any X11 desktop) the
 * window gets a WM_CLASS, a title and an icon, so it groups in the panel and
 * matches its .desktop file. */
#ifdef SLOP_X11
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/Xatom.h>
#include <X11/keysym.h>
#include <stdlib.h>
#include <string.h>
#include "x11.h"
#include "fb.h"
#include "lib.h"

static Display *dpy;
static Window win;
static GC gc;
static Visual *vis;
static int depth;
static Atom wm_delete, net_wm_name, net_wm_icon, utf8;
static int win_w, win_h;

static void present(const uint32_t *px, int stride, int x, int y, int w, int h) {
    if (!dpy) return;
    XImage img;
    memset(&img, 0, sizeof img);
    img.width = stride; img.height = y + h;
    img.format = ZPixmap; img.data = (char *)px;
    img.byte_order = LSBFirst; img.bitmap_unit = 32; img.bitmap_bit_order = LSBFirst; img.bitmap_pad = 32;
    img.depth = depth; img.bits_per_pixel = 32; img.bytes_per_line = stride * 4;
    img.red_mask = 0xff0000; img.green_mask = 0xff00; img.blue_mask = 0xff;
    XInitImage(&img);
    XPutImage(dpy, win, gc, &img, x, y, x, y, (unsigned)w, (unsigned)h);
}

int x11_open(int w, int h, const char *title, const char *res_class, const uint32_t *icon, int icon_size) {
    dpy = XOpenDisplay(0);
    if (!dpy) return -1;
    int scr = DefaultScreen(dpy);
    vis = DefaultVisual(dpy, scr);
    depth = DefaultDepth(dpy, scr);
    if (depth < 24 || vis->red_mask != 0xff0000 || vis->blue_mask != 0xff) { XCloseDisplay(dpy); dpy = 0; return -1; }
    /* don't open bigger than the screen */
    int sw = DisplayWidth(dpy, scr), sh = DisplayHeight(dpy, scr);
    if (w > sw - 40) w = sw - 40;
    if (h > sh - 80) h = sh - 80;
    win = XCreateSimpleWindow(dpy, RootWindow(dpy, scr), 0, 0, (unsigned)w, (unsigned)h, 0, 0, 0x2f6fd6);
    XSelectInput(dpy, win, ExposureMask | KeyPressMask | KeyReleaseMask | ButtonPressMask | ButtonReleaseMask |
                 PointerMotionMask | StructureNotifyMask | FocusChangeMask | LeaveWindowMask);
    gc = XCreateGC(dpy, win, 0, 0);
    wm_delete = XInternAtom(dpy, "WM_DELETE_WINDOW", False);
    XSetWMProtocols(dpy, win, &wm_delete, 1);
    net_wm_name = XInternAtom(dpy, "_NET_WM_NAME", False);
    net_wm_icon = XInternAtom(dpy, "_NET_WM_ICON", False);
    utf8 = XInternAtom(dpy, "UTF8_STRING", False);
    XClassHint ch = { (char *)res_class, (char *)res_class };
    XSetClassHint(dpy, win, &ch);
    XSizeHints sz = { 0 };
    sz.flags = PMinSize;
    sz.min_width = 320; sz.min_height = 240;
    XSetWMNormalHints(dpy, win, &sz);
    x11_title(title);
    if (icon && icon_size > 0) {                   /* _NET_WM_ICON: width, height, ARGB pixels as longs */
        size_t n = 2 + (size_t)icon_size * icon_size;
        unsigned long *d = malloc(n * sizeof *d);
        d[0] = (unsigned long)icon_size; d[1] = (unsigned long)icon_size;
        for (size_t i = 0; i < (size_t)icon_size * icon_size; i++) d[2 + i] = icon[i];
        XChangeProperty(dpy, win, net_wm_icon, XA_CARDINAL, 32, PropModeReplace, (unsigned char *)d, (int)n);
        free(d);
    }
    XMapWindow(dpy, win);
    XFlush(dpy);
    win_w = w; win_h = h;
    fb_resize(w, h);
    fb_ok = 1;
    fb_set_presenter(present);
    return 0;
}

void x11_title(const char *t) {
    if (!dpy) return;
    XStoreName(dpy, win, t);
    XChangeProperty(dpy, win, net_wm_name, utf8, 8, PropModeReplace, (const unsigned char *)t, (int)strlen(t));
}
int x11_fd(void) { return dpy ? ConnectionNumber(dpy) : -1; }
void x11_flush(void) { if (dpy) XFlush(dpy); }
void x11_size(int *w, int *h) { *w = win_w; *h = win_h; }

/* keysyms to the byte a terminal would send; 0 = not a character */
static int sym_char(KeySym s) {
    switch (s) {
    case XK_Return: case XK_KP_Enter: return '\n';
    case XK_Tab: case XK_ISO_Left_Tab: return '\t';
    case XK_BackSpace: return '\b';
    case XK_Escape: return 27;
    case XK_KP_Divide: return '/';
    case XK_KP_Multiply: return '*';
    case XK_KP_Subtract: return '-';
    case XK_KP_Add: return '+';
    }
    if (s >= XK_KP_0 && s <= XK_KP_9) return '0' + (int)(s - XK_KP_0);
    if (s >= 0x20 && s < 0x7f) return (int)s;
    return 0;
}

int x11_pump(const x11_handlers *h) {
    if (!dpy) return 0;
    int any = 0;
    while (XPending(dpy)) {
        XEvent e;
        XNextEvent(dpy, &e);
        any = 1;
        switch (e.type) {
        case Expose:
            if (e.xexpose.count == 0) h->expose();
            break;
        case ConfigureNotify:
            if (e.xconfigure.width != win_w || e.xconfigure.height != win_h) {
                win_w = e.xconfigure.width; win_h = e.xconfigure.height;
                h->resize(win_w, win_h);
            }
            break;
        case ClientMessage:
            if ((Atom)e.xclient.data.l[0] == wm_delete) h->close();
            break;
        case KeyPress: case KeyRelease: {
            int down = e.type == KeyPress;
            /* X keycodes are Linux key codes + 8 (evdev/libinput servers, Xvfb) */
            int code = (int)e.xkey.keycode - 8;
            KeySym sym = 0;
            char buf[8];
            XKeyEvent k = e.xkey;
            k.state &= ~(ControlMask | Mod1Mask);       /* the layout's character, without Ctrl/Alt mangling */
            XLookupString(&k, buf, sizeof buf, &sym, 0);
            int ch = sym_char(sym);
            if (IsModifierKey(sym) || sym == XK_Caps_Lock || !ch || !down) h->key(code, down, 0);
            else h->key(code, 1, ch);
            break;
        }
        case ButtonPress: case ButtonRelease: {
            int b = e.xbutton.button, down = e.type == ButtonPress;
            if (b == 4 || b == 5) { if (down) h->wheel(b == 4 ? 1 : -1); break; }
            int bit = b == 1 ? 1 : b == 3 ? 2 : b == 2 ? 4 : 0;
            h->button(e.xbutton.x, e.xbutton.y, bit, down);
            break;
        }
        case MotionNotify: {
            XEvent n;      /* skip to the newest position */
            while (XCheckTypedWindowEvent(dpy, win, MotionNotify, &n)) e = n;
            h->motion(e.xmotion.x, e.xmotion.y);
            break;
        }
        case FocusOut:
            h->key(-1, 0, 0);                         /* forget held modifiers */
            break;
        }
    }
    return any;
}
#endif
