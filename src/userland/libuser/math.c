#include <math.h>
#include <stdint.h>

/* Small freestanding math helpers for game ports. Not a full libm: good enough
 * for software renderers (Doom/Quake-class) and common libc expectations.
 * Some symbols are weak because tcc/razos/compat.c provides strong versions
 * for the on-OS TCC runtime libc; normal libuser-linked programs use these. */

#define WEAK __attribute__((weak))

WEAK double fabs(double x) { return x < 0.0 ? -x : x; }
float fabsf(float x) { return x < 0.0f ? -x : x; }

WEAK double floor(double x)
{
    long long i = (long long)x;
    if (x < 0.0 && (double)i != x)
        i--;
    return (double)i;
}

WEAK double ceil(double x)
{
    long long i = (long long)x;
    if (x > 0.0 && (double)i != x)
        i++;
    return (double)i;
}

float floorf(float x) { return (float)floor((double)x); }
float ceilf(float x) { return (float)ceil((double)x); }

WEAK double fmod(double x, double y)
{
    if (y == 0.0)
        return 0.0;
    return x - (double)((long long)(x / y)) * y;
}

WEAK double sqrt(double x)
{
    if (x <= 0.0)
        return 0.0;
    /* Newton-Raphson. */
    double g = x;
    for (int i = 0; i < 32; i++)
    {
        double ng = 0.5 * (g + x / g);
        if (ng == g)
            break;
        g = ng;
    }
    return g;
}

float sqrtf(float x) { return (float)sqrt((double)x); }

WEAK double ldexp(double x, int exp)
{
    while (exp > 0) { x *= 2.0; exp--; }
    while (exp < 0) { x *= 0.5; exp++; }
    return x;
}

double frexp(double x, int* exp)
{
    int e = 0;
    if (x == 0.0)
    {
        *exp = 0;
        return 0.0;
    }
    int sign = 1;
    if (x < 0.0) { sign = -1; x = -x; }
    while (x >= 1.0) { x *= 0.5; e++; }
    while (x < 0.5)  { x *= 2.0; e--; }
    *exp = e;
    return sign * x;
}

static double _exp(double x)
{
    int k = (int)(x * 1.4426950408889634 + (x >= 0 ? 0.5 : -0.5));
    double r = x - (double)k * 0.6931471805599453;
    double term = 1.0, sum = 1.0;
    for (int i = 1; i < 20; i++)
    {
        term *= r / (double)i;
        sum += term;
        if (fabs(term) < 1e-12)
            break;
    }
    return ldexp(sum, k);
}

static double _log(double x)
{
    if (x <= 0.0)
        return -HUGE_VAL;
    int e;
    double m = frexp(x, &e);
    double z = (m - 1.0) / (m + 1.0);
    double z2 = z * z;
    double term = z;
    double sum = z;
    for (int i = 1; i < 20; i++)
    {
        term *= z2;
        sum += term / (double)(2 * i + 1);
    }
    return 2.0 * sum + (double)e * 0.6931471805599453;
}

WEAK double pow(double x, double y)
{
    if (x == 0.0)
        return 0.0;
    int yi = (int)y;
    if ((double)yi == y)
    {
        double r = 1.0;
        int e = yi < 0 ? -yi : yi;
        double b = x;
        while (e > 0)
        {
            if (e & 1) r *= b;
            b *= b;
            e >>= 1;
        }
        return yi < 0 ? 1.0 / r : r;
    }
    if (x < 0.0)
        return 0.0;
    return _exp(y * _log(x));
}

#define M_PI 3.14159265358979323846

static double _fmod_pi(double x)
{
    double two_pi = 2.0 * M_PI;
    long long k = (long long)(x / two_pi);
    x -= (double)k * two_pi;
    if (x > M_PI) x -= two_pi;
    if (x < -M_PI) x += two_pi;
    return x;
}

double sin(double x)
{
    x = _fmod_pi(x);
    double term = x, sum = x;
    double x2 = x * x;
    for (int i = 1; i < 12; i++)
    {
        term *= -x2 / (double)((2 * i) * (2 * i + 1));
        sum += term;
    }
    return sum;
}

double cos(double x)
{
    x = _fmod_pi(x);
    double term = 1.0, sum = 1.0;
    double x2 = x * x;
    for (int i = 1; i < 12; i++)
    {
        term *= -x2 / (double)((2 * i - 1) * (2 * i));
        sum += term;
    }
    return sum;
}

double tan(double x) { double c = cos(x); return c == 0.0 ? 0.0 : sin(x) / c; }

double atan(double x)
{
    int inv = 0, neg = 0;
    if (x < 0.0) { neg = 1; x = -x; }
    if (x > 1.0) { inv = 1; x = 1.0 / x; }
    double term = x, sum = x;
    double x2 = x * x;
    for (int i = 1; i < 30; i++)
    {
        term *= -x2;
        sum += term / (double)(2 * i + 1);
    }
    if (inv) sum = M_PI / 2.0 - sum;
    return neg ? -sum : sum;
}

double atan2(double y, double x)
{
    if (x > 0.0) return atan(y / x);
    if (x < 0.0 && y >= 0.0) return atan(y / x) + M_PI;
    if (x < 0.0 && y < 0.0) return atan(y / x) - M_PI;
    if (x == 0.0 && y > 0.0) return M_PI / 2.0;
    if (x == 0.0 && y < 0.0) return -M_PI / 2.0;
    return 0.0;
}

float sinf(float x) { return (float)sin((double)x); }
float cosf(float x) { return (float)cos((double)x); }
