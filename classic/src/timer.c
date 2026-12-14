/* Time without interrupts: calibrate the TSC against PIT channel 0. */
#include "timer.h"
#include "io.h"
#include "lib.h"
#include "console.h"

static uint64_t tsc0;
static uint32_t tsc_per_ms = 1000000;

static uint16_t pit_read(void) {
    outb(0x43, 0x00);                       /* latch channel 0 */
    uint8_t lo = inb(0x40), hi = inb(0x40);
    return (uint16_t)(hi << 8 | lo);
}
void timer_init(void) {
    outb(0x43, 0x34);                       /* ch0, lo/hi, mode 2 */
    outb(0x40, 0); outb(0x40, 0);           /* reload 65536 */
    uint16_t prev = pit_read();
    uint32_t elapsed = 0;
    uint64_t start = rdtsc();
    while (elapsed < 59659) {               /* 50 ms at 1.193182 MHz */
        uint16_t now = pit_read();
        elapsed += (uint16_t)(prev - now);
        prev = now;
    }
    uint64_t dt = rdtsc() - start;
    uint32_t per = (uint32_t)udiv64(dt, 50);
    if (per > 1000) tsc_per_ms = per;
    tsc0 = rdtsc();
}
uint32_t timer_ms(void) { return (uint32_t)udiv64(rdtsc() - tsc0, tsc_per_ms); }
int timer_sleep(uint32_t ms) {
    uint32_t end = timer_ms() + ms;
    while ((int32_t)(end - timer_ms()) > 0) {
        if (console_break()) return 1;
        cpu_relax();
    }
    return 0;
}
