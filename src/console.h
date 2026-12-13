#pragma once
#include <stdint.h>
#include <stddef.h>

#define CON_W 80
#define CON_H 25

void console_init(void);
void console_clear(void);
void console_goto(int x, int y);
void console_set_color(uint8_t c);
uint8_t console_get_color(void);
void kputc(char c);
void kputs(const char *s);
void kprintf(const char *fmt, ...);

void console_poll(void);
int console_trygetc(void);      /* -1 if nothing waiting */
char console_getc(void);        /* blocks */
int console_break(void);        /* 1 if Ctrl-C was pressed (and clears it) */
int console_readline(char *buf, size_t max); /* -1 on Ctrl-C */
