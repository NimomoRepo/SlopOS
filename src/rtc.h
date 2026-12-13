#pragma once
typedef struct { int year, month, day, hour, min, sec; } rtc_time;
void rtc_read(rtc_time *t);
