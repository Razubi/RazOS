// RazOS libc compatibility layer for the TinyCC port.
//
// TCC assumes a Unix-like libc; RazOS's libuser is much smaller. This file
// provides the handful of missing pieces TCC links against:
//   - setjmp/longjmp (i386 context switch used by TCC's error recovery)
//   - ldexp (float constant parsing in the preprocessor)
//   - strtod/strtof/strtold (number token conversion)
//   - gettimeofday (used for __DATE__/time stamps)
//   - qsort (sorting symbols when writing ELF symbol tables)

#include <stddef.h>
#include <stdint.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <math.h>
#include <setjmp.h>
#include <unistd.h>
#include <sys/time.h>
#include <sys/mman.h>

// ---- setjmp / longjmp -------------------------------------------------------
//
// jmp_buf layout (see include/setjmp.h): ebx, esi, edi, ebp, esp, eip.
// Naked functions: the compiler emits no prologue/epilogue, so restoring ebp
// and esp by hand is safe. env travels in ecx and the longjmp value in edx so
// neither is clobbered by restoring the saved registers.

__attribute__((naked)) int setjmp(jmp_buf env)
{
    __asm__ volatile(
        "movl 4(%esp), %ecx\n\t"
        "movl %ebx, 0(%ecx)\n\t"
        "movl %esi, 4(%ecx)\n\t"
        "movl %edi, 8(%ecx)\n\t"
        "movl %ebp, 12(%ecx)\n\t"
        "leal 4(%esp), %edx\n\t"
        "movl %edx, 16(%ecx)\n\t"
        "movl (%esp), %edx\n\t"
        "movl %edx, 20(%ecx)\n\t"
        "xorl %eax, %eax\n\t"
        "ret\n\t");
}

__attribute__((naked, noreturn)) void longjmp(jmp_buf env, int val)
{
    __asm__ volatile(
        "movl 4(%esp), %ecx\n\t"
        "movl 8(%esp), %edx\n\t"
        "movl 0(%ecx), %ebx\n\t"
        "movl 4(%ecx), %esi\n\t"
        "movl 8(%ecx), %edi\n\t"
        "movl 12(%ecx), %ebp\n\t"
        "movl 16(%ecx), %esp\n\t"
        "movl %edx, %eax\n\t"
        "testl %eax, %eax\n\t"
        "jnz .Llongjmp_done\n\t"
        "incl %eax\n\t"
        ".Llongjmp_done:\n\t"
        "jmp *20(%ecx)\n\t");
}

// ---- floating point helpers ------------------------------------------------

double ldexp(double x, int exp)
{
    while (exp > 0) { x *= 2.0; exp--; }
    while (exp < 0) { x *= 0.5; exp++; }
    return x;
}

double fabs(double x)
{
    return x < 0 ? -x : x;
}

double floor(double x)
{
    double t = (double)(long long)x;
    if (x < 0 && t != x)
        t -= 1.0;
    return t;
}

double ceil(double x)
{
    double t = (double)(long long)x;
    if (x > 0 && t != x)
        t += 1.0;
    return t;
}

double fmod(double x, double y)
{
    if (y == 0)
        return 0;
    return x - (double)(long long)(x / y) * y;
}

double sqrt(double x)
{
    if (x <= 0)
        return 0;
    double r = x > 1 ? x : 1;
    for (int i = 0; i < 32; i++)
        r = 0.5 * (r + x / r);
    return r;
}

double pow(double x, double y)
{
    long long n = (long long)y;
    if ((double)n != y)
        return sqrt(x); // only integral powers (and square roots) are supported
    double r = 1;
    long long e = n < 0 ? -n : n;
    while (e > 0)
    {
        if (e & 1)
            r *= x;
        x *= x;
        e >>= 1;
    }
    return n < 0 ? 1 / r : r;
}

// Parse a C floating-point literal (decimal or 0x hex with p exponent).
static long double parse_float(const char* nptr, char** endptr)
{
    const char* p = nptr;
    while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r' || *p == '\f' || *p == '\v')
        p++;

    int neg = 0;
    if (*p == '+' || *p == '-')
    {
        neg = (*p == '-');
        p++;
    }

    long double val = 0.0L;
    int any = 0;
    int exp2 = 0;
    int exp10 = 0;
    int isHex = 0;

    if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X'))
    {
        isHex = 1;
        p += 2;
    }

    for (;;)
    {
        int d;
        if (*p >= '0' && *p <= '9')
            d = *p - '0';
        else if (isHex && *p >= 'a' && *p <= 'f')
            d = *p - 'a' + 10;
        else if (isHex && *p >= 'A' && *p <= 'F')
            d = *p - 'A' + 10;
        else
            break;
        val = val * (isHex ? 16.0L : 10.0L) + d;
        any = 1;
        p++;
    }

    if (*p == '.')
    {
        p++;
        for (;;)
        {
            int d;
            if (*p >= '0' && *p <= '9')
                d = *p - '0';
            else if (isHex && *p >= 'a' && *p <= 'f')
                d = *p - 'a' + 10;
            else if (isHex && *p >= 'A' && *p <= 'F')
                d = *p - 'A' + 10;
            else
                break;
            val = val * (isHex ? 16.0L : 10.0L) + d;
            if (isHex)
                exp2 -= 4;
            else
                exp10--;
            any = 1;
            p++;
        }
    }

    if (any && ((isHex && (*p == 'p' || *p == 'P')) ||
                (!isHex && (*p == 'e' || *p == 'E'))))
    {
        int eneg = 0;
        p++;
        if (*p == '+' || *p == '-')
        {
            eneg = (*p == '-');
            p++;
        }
        int e = 0;
        while (*p >= '0' && *p <= '9')
        {
            e = e * 10 + (*p - '0');
            p++;
        }
        if (eneg)
            e = -e;
        if (isHex)
            exp2 += e;
        else
            exp10 += e;
    }

    while (exp2 > 0) { val *= 2.0L; exp2--; }
    while (exp2 < 0) { val *= 0.5L; exp2++; }
    while (exp10 > 0) { val *= 10.0L; exp10--; }
    while (exp10 < 0) { val /= 10.0L; exp10++; }

    if (endptr)
        *endptr = (char*)(any ? p : nptr);
    return neg ? -val : val;
}

double strtod(const char* nptr, char** endptr)
{
    return (double)parse_float(nptr, endptr);
}

float strtof(const char* nptr, char** endptr)
{
    return (float)parse_float(nptr, endptr);
}

long double strtold(const char* nptr, char** endptr)
{
    return parse_float(nptr, endptr);
}

// ---- time -------------------------------------------------------------------

int gettimeofday(struct timeval* tv, void* tz)
{
    (void)tz;
    if (tv)
    {
        tv->tv_sec = (long)time(0);
        tv->tv_usec = 0;
    }
    return 0;
}

// Civil date from a Unix timestamp (UTC), no timezone handling.
struct tm* gmtime(const time_t* t)
{
    static struct tm result;
    long long secs = t ? (long long)*t : 0;
    long long days = secs / 86400;
    long long rem = secs % 86400;
    if (rem < 0)
    {
        rem += 86400;
        days--;
    }

    result.tm_hour = (int)(rem / 3600);
    result.tm_min = (int)((rem % 3600) / 60);
    result.tm_sec = (int)(rem % 60);
    result.tm_isdst = 0;

    // 1970-01-01 was a Thursday (wday 4).
    result.tm_wday = (int)((days % 7 + 7 + 4) % 7);

    // Howard Hinnant's civil_from_days.
    long long z = days + 719468;
    long long era = (z >= 0 ? z : z - 146096) / 146097;
    unsigned long long doe = (unsigned long long)(z - era * 146097);
    unsigned long long yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    long long y = (long long)yoe + era * 400;
    unsigned long long doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    unsigned long long mp = (5 * doy + 2) / 153;
    unsigned long long d = doy - (153 * mp + 2) / 5 + 1;
    unsigned long long m = mp < 10 ? mp + 3 : mp - 9;
    y += (m <= 2);

    result.tm_year = (int)(y - 1900);
    result.tm_mon = (int)(m - 1);
    result.tm_mday = (int)d;
    result.tm_yday = 0;
    return &result;
}

struct tm* localtime(const time_t* t)
{
    return gmtime(t); // UTC only
}

time_t mktime(struct tm* tm)
{
    if (!tm)
        return (time_t)-1;
    int y = tm->tm_year + 1900;
    int m = tm->tm_mon + 1;
    long long days = (1461LL * (y + 4800 + (m - 14) / 12)) / 4
                   - (367LL * (m - 2 - (m - 14) / 12 * 12)) / 12
                   + 1 + (y - 100) / 100 - (y - 100) / 400 + 1;
    days -= 2440588;
    long long secs = days * 86400 + tm->tm_hour * 3600 + tm->tm_min * 60 + tm->tm_sec;
    return (time_t)secs;
}

// ---- strtoll / strtoull -------------------------------------------------------

static unsigned long long parse_ull(const char* s, char** endptr, int base, int* neg)
{
    const char* p = s;
    while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')
        p++;
    *neg = 0;
    if (*p == '+' || *p == '-')
    {
        *neg = (*p == '-');
        p++;
    }
    if ((base == 0 || base == 16) && p[0] == '0' && (p[1] == 'x' || p[1] == 'X'))
    {
        p += 2;
        base = 16;
    }
    else if (base == 0)
    {
        base = (p[0] == '0') ? 8 : 10;
    }

    unsigned long long v = 0;
    int any = 0;
    for (;;)
    {
        int d;
        if (*p >= '0' && *p <= '9')
            d = *p - '0';
        else if (*p >= 'a' && *p <= 'z')
            d = *p - 'a' + 10;
        else if (*p >= 'A' && *p <= 'Z')
            d = *p - 'A' + 10;
        else
            break;
        if (d >= base)
            break;
        v = v * (unsigned)base + (unsigned)d;
        any = 1;
        p++;
    }
    if (endptr)
        *endptr = (char*)(any ? p : s);
    return v;
}

long long strtoll(const char* s, char** endptr, int base)
{
    int neg;
    unsigned long long v = parse_ull(s, endptr, base, &neg);
    return neg ? -(long long)v : (long long)v;
}

unsigned long long strtoull(const char* s, char** endptr, int base)
{
    int neg;
    return parse_ull(s, endptr, base, &neg);
}

// ---- sscanf (subset: %d %u %x %s %c and literal characters) -----------------

int sscanf(const char* str, const char* fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    const char* s = str;
    int matched = 0;

    while (*fmt)
    {
        if (*fmt == ' ' || *fmt == '\t')
        {
            while (*s == ' ' || *s == '\t' || *s == '\n')
                s++;
            fmt++;
            continue;
        }
        if (*fmt != '%')
        {
            if (*s != *fmt)
                break;
            s++;
            fmt++;
            continue;
        }

        fmt++;
        int lng = 0;
        while (*fmt == 'l')
        {
            lng++;
            fmt++;
        }
        char conv = *fmt++;
        if (conv == '%')
        {
            if (*s != '%')
                break;
            s++;
            continue;
        }
        while (*s == ' ' || *s == '\t' || *s == '\n')
            s++;
        if (!*s)
            break;

        if (conv == 'd' || conv == 'u' || conv == 'x' || conv == 'i')
        {
            char* end;
            int base = (conv == 'x') ? 16 : (conv == 'i' ? 0 : 10);
            long long v = strtoll(s, &end, base);
            if (end == s)
                break;
            if (lng >= 2)
                *va_arg(ap, long long*) = v;
            else if (lng == 1)
                *va_arg(ap, long*) = (long)v;
            else
                *va_arg(ap, int*) = (int)v;
            s = end;
            matched++;
        }
        else if (conv == 's')
        {
            char* out = va_arg(ap, char*);
            while (*s && *s != ' ' && *s != '\t' && *s != '\n')
                *out++ = *s++;
            *out = '\0';
            matched++;
        }
        else if (conv == 'c')
        {
            char* out = va_arg(ap, char*);
            *out = *s++;
            matched++;
        }
        else
        {
            break;
        }
    }

    va_end(ap);
    return matched;
}

// ---- mprotect ---------------------------------------------------------------
// RazOS user pages are always writable+executable (no NX support), so there is
// nothing to change.

int mprotect(void* addr, size_t len, int prot)
{
    (void)addr;
    (void)len;
    (void)prot;
    return 0;
}

// ---- misc POSIX helpers ------------------------------------------------------

int remove(const char* path)
{
    return unlink(path);
}

int execvp(const char* file, char* const argv[])
{
    extern char** environ;
    if (!file || !*file)
        return -1;
    if (strchr(file, '/'))
        return execve(file, argv, environ);

    const char* path = getenv("PATH");
    if (!path || !*path)
        path = "/bin:/usr/bin";
    char buf[256];
    while (*path)
    {
        const char* colon = strchr(path, ':');
        size_t len = colon ? (size_t)(colon - path) : strlen(path);
        if (len + strlen(file) + 2 < sizeof(buf))
        {
            memcpy(buf, path, len);
            buf[len] = '/';
            strcpy(buf + len + 1, file);
            execve(buf, argv, environ); // returns only on failure
        }
        if (!colon)
            break;
        path = colon + 1;
    }
    return -1;
}

// ---- qsort ------------------------------------------------------------------

void qsort(void* base, size_t nmemb, size_t size,
           int (*compar)(const void*, const void*))
{
    unsigned char* b = (unsigned char*)base;

    // Insertion sort: small symbol tables, and it keeps equal elements in
    // their original order (stable), which TCC's ELF symbol output likes.
    for (size_t i = 1; i < nmemb; i++)
    {
        size_t j = i;
        while (j > 0 && compar(b + (j - 1) * size, b + j * size) > 0)
        {
            unsigned char tmp[64];
            if (size <= sizeof(tmp))
            {
                memcpy(tmp, b + j * size, size);
                memcpy(b + j * size, b + (j - 1) * size, size);
                memcpy(b + (j - 1) * size, tmp, size);
            }
            else
            {
                for (size_t k = 0; k < size; k++)
                {
                    unsigned char t = b[j * size + k];
                    b[j * size + k] = b[(j - 1) * size + k];
                    b[(j - 1) * size + k] = t;
                }
            }
            j--;
        }
    }
}
