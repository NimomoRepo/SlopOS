#pragma once
/* SlopDE: the Slop Desktop Environment. */
extern int de_active;
int de_main(int argc, char **argv);   /* the slopde program */
int de_start(void);
void de_stop(void);
int de_key(int c);
void de_mouse(int dx, int dy, int buttons);
void de_wheel(int dz);
void de_term_changed(void);
void de_poweroff(void);
