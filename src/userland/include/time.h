#pragma once
#include <stdint.h>

typedef uint32_t time_t;
typedef uint32_t clock_t;

#define CLOCKS_PER_SEC 100

time_t time(time_t* tloc);
clock_t clock(void);
int sleep(unsigned int seconds);
int usleep(unsigned int usec);
