#include <time.h>
#include <unistd.h>
#include <stddef.h>

// No RTC yet: clock time is seconds/ticks since boot (CLOCKS_PER_SEC = 100,
// matching the 100 Hz PIT estimate used by get_ticks).

time_t time(time_t* tloc)
{
    time_t t = (time_t)(get_ticks() / 100);
    if (tloc)
        *tloc = t;
    return t;
}

clock_t clock(void)
{
    return (clock_t)get_ticks();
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
