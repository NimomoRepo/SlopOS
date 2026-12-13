/* CMOS real-time clock. */
#include "rtc.h"
#include "io.h"

static int cmos(int reg) { outb(0x70, (uint8_t)reg); return inb(0x71); }
static int bcd(int v) { return (v & 15) + (v >> 4) * 10; }
void rtc_read(rtc_time *t) {
    for (int i = 0; i < 1000 && (cmos(0x0A) & 0x80); i++) {}
    int sec = cmos(0), min = cmos(2), hour = cmos(4), day = cmos(7), mon = cmos(8), year = cmos(9);
    int fmt = cmos(0x0B);
    if (!(fmt & 4)) {
        sec = bcd(sec); min = bcd(min); day = bcd(day); mon = bcd(mon); year = bcd(year);
        hour = bcd(hour & 0x7F) | (hour & 0x80);
    }
    if (!(fmt & 2) && (hour & 0x80)) hour = ((hour & 0x7F) + 12) % 24;
    t->sec = sec; t->min = min; t->hour = hour & 0x7F; t->day = day; t->month = mon; t->year = 2000 + year;
}
