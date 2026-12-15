#pragma once
#include <stdint.h>

typedef struct {
    void (*key)(int linux_code, int down, int ch);   /* ch: the character typed (layout-aware), or 0 */
    void (*motion)(int x, int y);
    void (*button)(int x, int y, int bit, int down); /* bit: 1 left, 2 right, 4 middle */
    void (*wheel)(int dz);
    void (*resize)(int w, int h);
    void (*expose)(void);
    void (*close)(void);
} x11_handlers;

/* open a w*h window and point the framebuffer layer at it; icon is ARGB, icon_size^2 */
int x11_open(int w, int h, const char *title, const char *res_class, const uint32_t *icon, int icon_size);
void x11_title(const char *t);
int x11_fd(void);
int x11_pump(const x11_handlers *h);   /* handle every queued event; 1 if there were any */
void x11_flush(void);
void x11_size(int *w, int *h);
