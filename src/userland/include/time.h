#pragma once
#include <stdint.h>

typedef uint32_t time_t;
typedef uint32_t clock_t;

#define CLOCKS_PER_SEC 100

// Broken-down time (UTC; RazOS has no timezone database).
struct tm {
    int tm_sec;
    int tm_min;
    int tm_hour;
    int tm_mday;
    int tm_mon;   // 0-11
    int tm_year;  // years since 1900
    int tm_wday;  // 0-6, Sunday = 0
    int tm_yday;  // 0-365
    int tm_isdst;
};

time_t time(time_t* tloc);
clock_t clock(void);
int sleep(unsigned int seconds);
int usleep(unsigned int usec);

struct tm* gmtime(const time_t* t);
struct tm* localtime(const time_t* t);
time_t mktime(struct tm* tm);

// Wall-clock time from the CMOS RTC (SYS_GET_TIME). Fields are already
// decoded from BCD; year is the full year (e.g. 2026). Returns 0 on success.
typedef struct {
    uint8_t second;
    uint8_t minute;
    uint8_t hour;
    uint8_t day;
    uint8_t month;
    uint16_t year;
} RtcTime;

int get_time(RtcTime* time);
