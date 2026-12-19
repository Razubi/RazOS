#include <time.h>
#include <unistd.h>
#include <stddef.h>

// Wall clock: SYS_GET_TIME reads the CMOS RTC. time() converts the RTC
// calendar fields to seconds since the Unix epoch. clock() stays tick-based
// (process/uptime time, CLOCKS_PER_SEC = 100, matching the 100 Hz PIT).

// Days since 1970-01-01 for a civil date (Howard Hinnant's algorithm).
static int32_t days_from_civil(int y, unsigned m, unsigned d)
{
    y -= m <= 2;
    const int era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = (unsigned)(y - era * 400);                       // [0, 399]
    const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;  // [0, 365]
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;           // [0, 146096]
    return (int32_t)(era * 146097 + (int)doe - 719468);
}

// Inverse of days_from_civil: split a day count into a civil date.
static void civil_from_days(int32_t z, int* y, unsigned* m, unsigned* d)
{
    z += 719468;
    const int era = (z >= 0 ? z : z - 146096) / 146097;
    const unsigned doe = (unsigned)(z - era * 146097);                   // [0, 146096]
    const unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const int yy = (int)yoe + era * 400;
    const unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);         // [0, 365]
    const unsigned mp = (5 * doy + 2) / 153;                              // [0, 11]
    const unsigned dd = doy - (153 * mp + 2) / 5 + 1;                     // [1, 31]
    const unsigned mm = mp + (mp < 10 ? 3 : -9);                          // [1, 12]
    *y = yy + (mm <= 2);
    *m = mm;
    *d = dd;
}

time_t time(time_t* tloc)
{
    RtcTime rt;
    time_t t;
    if (get_time(&rt) == 0)
    {
        int32_t days = days_from_civil((int)rt.year, rt.month, rt.day);
        t = (time_t)((int64_t)days * 86400 +
                     (int64_t)rt.hour * 3600 + (int64_t)rt.minute * 60 + rt.second);
    }
    else
    {
        t = (time_t)(get_ticks() / 100); // fallback: seconds since boot
    }
    if (tloc)
        *tloc = t;
    return t;
}

clock_t clock(void)
{
    return (clock_t)get_ticks();
}

// Shared static result, as POSIX permits (gmtime/localtime are not reentrant).
static struct tm g_Tm;

struct tm* gmtime(const time_t* t)
{
    if (!t)
        return NULL;
    int64_t secs = (int64_t)(*t);
    int32_t days = (int32_t)(secs / 86400);
    int32_t rem = (int32_t)(secs % 86400);
    if (rem < 0)
    {
        rem += 86400;
        days -= 1;
    }
    int y;
    unsigned m, d;
    civil_from_days(days, &y, &m, &d);
    g_Tm.tm_hour = rem / 3600;
    g_Tm.tm_min = (rem % 3600) / 60;
    g_Tm.tm_sec = rem % 60;
    g_Tm.tm_mday = (int)d;
    g_Tm.tm_mon = (int)m - 1;
    g_Tm.tm_year = y - 1900;
    g_Tm.tm_wday = (int)(((days % 7) + 11) % 7); // 1970-01-01 was a Thursday (4)
    g_Tm.tm_yday = (int)(days - days_from_civil(y, 1, 1));
    g_Tm.tm_isdst = 0;
    return &g_Tm;
}

struct tm* localtime(const time_t* t)
{
    return gmtime(t); // UTC only: no timezone database
}

time_t mktime(struct tm* tm)
{
    if (!tm)
        return (time_t)-1;
    int mon = tm->tm_mon;
    int year = tm->tm_year + 1900;
    if (mon < 0 || mon > 11)
        return (time_t)-1;
    int32_t days = days_from_civil(year, (unsigned)mon + 1, (unsigned)tm->tm_mday);
    int64_t secs = (int64_t)days * 86400 +
                   (int64_t)tm->tm_hour * 3600 + (int64_t)tm->tm_min * 60 + tm->tm_sec;
    tm->tm_wday = (int)(((days % 7) + 11) % 7);
    tm->tm_yday = (int)(days - days_from_civil(year, 1, 1));
    tm->tm_isdst = 0;
    return (time_t)secs;
}

int sleep(unsigned int seconds)
{
    // Named sleep_ticks in unistd.h (ticks, 100 Hz); avoid recursion via tick math.
    // Saturate instead of overflowing `seconds * 100` (100 Hz ticks).
    uint32_t ticks = (seconds > 42949672u) ? 0xFFFFFFFFu : seconds * 100u;
    sleep_ticks(ticks);
    return 0;
}

int usleep(unsigned int usec)
{
    uint32_t ticks = (usec + 9999u) / 10000u;
    if (ticks == 0)
        ticks = 1;
    sleep_ticks(ticks);
    return 0;
}
