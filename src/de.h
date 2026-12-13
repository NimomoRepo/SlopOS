#pragma once
/* SlopDE: the Slop Desktop Environment. */
extern int de_active;
int de_start(void);          /* 0 ok, -1 no framebuffer */
void de_stop(void);
int de_key(int c);           /* 1 if the desktop consumed the key */
void de_mouse(int dx, int dy, int buttons);
void de_wheel(int dz);
void de_tick(void);
void de_term_changed(void);
void de_poweroff(void);
