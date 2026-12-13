// sleep - sleep for N seconds (or Nm minutes).
#include <stdio.h>
#include <unistd.h>
#include <stdlib.h>
#include <string.h>

int main(int argc, char** argv, char** envp)
{
    (void)envp;
    if (argc < 2)
    {
        puts("Usage: sleep <seconds|Nm>");
        return 1;
    }
    const char* s = argv[1];
    long n = atol(s);
    if (n < 0)
        return 1;
    while (*s && ((*s >= '0' && *s <= '9')))
        s++;
    unsigned long long ticks = (unsigned long long)n * 100ULL;
    if (*s == 'm')
        ticks *= 60ULL;
    else if (*s != '\0' && *s != 's')
        return 1;
    sleep_ticks((uint32_t)ticks);
    return 0;
}
