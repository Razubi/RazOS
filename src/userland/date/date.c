// date - show the wall clock (CMOS RTC) and uptime.
#include <stdio.h>
#include <unistd.h>
#include <time.h>

static const char* const kWeekdays[7] = { "Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat" };
static const char* const kMonths[12] = {
    "Jan", "Feb", "Mar", "Apr", "May", "Jun",
    "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"
};

int main(int argc, char** argv, char** envp)
{
    (void)argc; (void)argv; (void)envp;

    RtcTime rt;
    if (get_time(&rt) == 0)
    {
        // tm_wday from the epoch conversion in gmtime keeps this simple.
        time_t t = time(NULL);
        struct tm* tm = gmtime(&t);
        const char* wd = (tm && tm->tm_wday >= 0 && tm->tm_wday < 7) ? kWeekdays[tm->tm_wday] : "???";
        const char* mo = (rt.month >= 1 && rt.month <= 12) ? kMonths[rt.month - 1] : "???";
        printf("%s %s %2u %02u:%02u:%02u %u\n",
               wd, mo, rt.day, rt.hour, rt.minute, rt.second, rt.year);
    }
    else
    {
        printf("date: RTC unavailable\n");
    }

    uint32_t ticks = get_ticks();
    printf("RazOS uptime: %u ticks (%u seconds since boot, 100 Hz PIT)\n",
           ticks, ticks / 100);
    return 0;
}
