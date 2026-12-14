#pragma once
#include <stdint.h>
void timer_init(void);
uint32_t timer_ms(void);         /* milliseconds since timer_init */
uint32_t uptime_s(void);         /* seconds since boot */
int timer_sleep(uint32_t ms);    /* returns 1 if interrupted by Ctrl-C */
