#pragma once
#include <stdint.h>
void timer_init(void);           /* calibrates the TSC against the PIT */
uint32_t timer_ms(void);         /* milliseconds since timer_init */
int timer_sleep(uint32_t ms);    /* returns 1 if interrupted by Ctrl-C */
