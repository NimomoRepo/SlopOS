#pragma once
#include <stdint.h>
#include <stddef.h>

#define CON_MAXW 128
#define CON_MAXH 48

/* special keys in the input queue (bytes >= 0x80) */
enum { K_UP = 0x80, K_DOWN, K_LEFT, K_RIGHT, K_HOME, K_END, K_DEL, K_PGUP, K_PGDN, K_ESC = 27 };

enum { CON_VGA, CON_FB, CON_TERM };
extern int con_w, con_h;
extern uint16_t con_cells[CON_MAXW * CON_MAXH];
extern int con_cx, con_cy;

void console_init(void);
void console_set_mode(int mode, int w, int h);
int console_mode(void);
void console_clear(void);
void console_goto(int x, int y);
void console_set_color(uint8_t c);
uint8_t console_get_color(void);
void console_flush(void);
uint32_t console_rgb(int idx);
void kputc(char c);
void kputs(const char *s);
void kprintf(const char *fmt, ...);
void serial_write(const char *s);

void mouse_init(void);
void console_wait(int ms);        /* wait up to ms (-1: forever) for input */
void console_raw(int on);         /* raw keys for us, or cooked for a program we run */
int console_is_tty(void);
int console_eof(void);            /* stdin is closed and the queue is empty */
void console_poll(void);
void console_push(int c);         /* inject a key/char into the input queue */
int console_trygetc(void);        /* -1 if nothing waiting */
char console_getc(void);          /* blocks */
int console_break(void);          /* 1 if Ctrl-C was pressed (and clears it) */

/* line editor. complete() fills up to max candidates for the word before the
 * cursor and returns how many; prompt() reprints the prompt. */
typedef struct {
    int history;
    int (*complete)(const char *line, int wordstart, char cand[][64], int max);
    void (*prompt)(void);
} rl_opts;
int console_readline(char *buf, size_t max);  /* -1 on Ctrl-C, -2 at end of input */
int console_readline_ex(char *buf, size_t max, const rl_opts *o);
