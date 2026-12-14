/* Wall-clock time (the kernel read the CMOS clock for us at boot). */
#include "rtc.h"
#include <time.h>

void rtc_read(rtc_time *t) {
    time_t now = time(0);
    struct tm tm;
    localtime_r(&now, &tm);
    t->sec = tm.tm_sec; t->min = tm.tm_min; t->hour = tm.tm_hour;
    t->day = tm.tm_mday; t->month = tm.tm_mon + 1; t->year = tm.tm_year + 1900;
}
