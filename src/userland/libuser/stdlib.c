#include <stdlib.h>
#include <string.h>
#include <stdio.h>

static void swap_bytes(unsigned char* a, unsigned char* b, size_t size)
{
    for (size_t i = 0; i < size; i++)
    {
        unsigned char t = a[i];
        a[i] = b[i];
        b[i] = t;
    }
}

static void qsort_impl(unsigned char* base, size_t nmemb, size_t size,
                       int (*compar)(const void*, const void*))
{
    if (nmemb < 2)
        return;
    size_t mid = nmemb / 2;
    size_t last = nmemb - 1;
    if (compar(base, base + mid * size) > 0) swap_bytes(base, base + mid * size, size);
    if (compar(base + mid * size, base + last * size) > 0) swap_bytes(base + mid * size, base + last * size, size);
    if (compar(base, base + mid * size) > 0) swap_bytes(base, base + mid * size, size);
    swap_bytes(base + mid * size, base + last * size, size);
    unsigned char* pivot = base + last * size;

    size_t i = 0;
    for (size_t j = 0; j < last; j++)
    {
        if (compar(base + j * size, pivot) <= 0)
        {
            swap_bytes(base + i * size, base + j * size, size);
            i++;
        }
    }
    swap_bytes(base + i * size, base + last * size, size);
    if (i > 0)
        qsort_impl(base, i, size, compar);
    if (i + 1 < nmemb)
        qsort_impl(base + (i + 1) * size, nmemb - i - 1, size, compar);
}

/* weak: compat.c provides a strong qsort for the on-OS TCC runtime libc. */
__attribute__((weak))
void qsort(void* base, size_t nmemb, size_t size,
           int (*compar)(const void*, const void*))
{
    if (!base || !compar || size == 0)
        return;
    qsort_impl((unsigned char*)base, nmemb, size, compar);
}

void* bsearch(const void* key, const void* base, size_t nmemb, size_t size,
              int (*compar)(const void*, const void*))
{
    size_t lo = 0, hi = nmemb;
    while (lo < hi)
    {
        size_t mid = lo + (hi - lo) / 2;
        const void* p = (const unsigned char*)base + mid * size;
        int c = compar(key, p);
        if (c == 0)
            return (void*)p;
        if (c > 0)
            lo = mid + 1;
        else
            hi = mid;
    }
    return 0;
}

int system(const char* command)
{
    // RazOS has no POSIX command shell; report "no shell available".
    (void)command;
    return command ? -1 : 1;
}

void __assert_fail(const char* expr, const char* file, int line)
{
    fprintf(stderr, "assertion failed: %s (%s:%d)\n",
            expr ? expr : "?", file ? file : "?", line);
    exit(134); // 128 + SIGABRT
}

double strtod(const char* s, char** endptr)
{
    if (!s)
    {
        if (endptr) *endptr = (char*)s;
        return 0.0;
    }
    const char* p = s;
    while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')
        p++;
    int neg = 0;
    if (*p == '+' || *p == '-')
    {
        neg = (*p == '-');
        p++;
    }
    double v = 0.0;
    int any = 0;
    while (*p >= '0' && *p <= '9')
    {
        v = v * 10.0 + (double)(*p - '0');
        p++;
        any = 1;
    }
    if (*p == '.')
    {
        p++;
        double scale = 0.1;
        while (*p >= '0' && *p <= '9')
        {
            v += (double)(*p - '0') * scale;
            scale *= 0.1;
            p++;
            any = 1;
        }
    }
    if (any && (*p == 'e' || *p == 'E'))
    {
        const char* e = p + 1;
        int eneg = 0;
        if (*e == '+' || *e == '-')
        {
            eneg = (*e == '-');
            e++;
        }
        if (*e >= '0' && *e <= '9')
        {
            int exp = 0;
            while (*e >= '0' && *e <= '9')
            {
                if (exp < 1000)
                    exp = exp * 10 + (*e - '0');
                e++;
            }
            for (int i = 0; i < exp; i++)
                v = eneg ? v / 10.0 : v * 10.0;
            p = e;
        }
    }
    if (endptr)
        *endptr = (char*)(any ? p : s);
    return neg ? -v : v;
}

double atof(const char* s)
{
    return strtod(s, 0);
}

float strtof(const char* s, char** endptr)
{
    return (float)strtod(s, endptr);
}
