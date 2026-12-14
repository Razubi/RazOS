#pragma once

/* Minimal <sys/time.h> for RazOS: only gettimeofday() (implemented on top of
 * the RTC-backed time() syscall in src/userland/tcc/razos/compat.c). */

struct timeval {
    long tv_sec;
    long tv_usec;
};

struct timezone {
    int tz_minuteswest;
    int tz_dsttime;
};

int gettimeofday(struct timeval* tv, void* tz);
