/* Time, from the Linux kernel's monotonic clock. */
#include "timer.h"
#include "console.h"
#include <time.h>
#include <poll.h>

static uint64_t t0;
static uint64_t now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000 + (uint64_t)ts.tv_nsec / 1000000;
}
void timer_init(void) { t0 = now_ms(); }
uint32_t timer_ms(void) { return (uint32_t)(now_ms() - t0); }
/* the machine's uptime, from /proc/uptime's clock */
uint32_t uptime_s(void) {
    struct timespec ts;
    clock_gettime(CLOCK_BOOTTIME, &ts);
    return (uint32_t)ts.tv_sec;
}
int timer_sleep(uint32_t ms) {
    uint32_t end = timer_ms() + ms;
    for (;;) {
        if (console_break()) return 1;
        int32_t left = (int32_t)(end - timer_ms());
        if (left <= 0) return 0;
        console_wait(left > 20 ? 20 : left);
    }
}
