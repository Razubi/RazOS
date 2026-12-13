// date - show tick-based clock info (no RTC driver yet).
#include <stdio.h>
#include <unistd.h>
#include <time.h>

int main(int argc, char** argv, char** envp)
{
    (void)argc; (void)argv; (void)envp;
    uint32_t ticks = get_ticks();
    printf("RazOS uptime: %u ticks (%u seconds since boot, 100 Hz PIT)\n",
           ticks, ticks / 100);
    return 0;
}
