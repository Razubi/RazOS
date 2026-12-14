#pragma once

/* Minimal math library for RazOS user programs. Only what is implemented in
 * src/userland/tcc/razos/compat.c (plus a few compiler builtins) exists. */

#define HUGE_VAL (__builtin_huge_val())
#define INFINITY (__builtin_inff())
#define NAN (__builtin_nanf(""))

#define isnan(x) __builtin_isnan(x)
#define isinf(x) __builtin_isinf_sign(x)
#define isfinite(x) __builtin_isfinite(x)
#define signbit(x) __builtin_signbit(x)

double fabs(double x);
double ldexp(double x, int exp);
double frexp(double x, int* exp);
double floor(double x);
double ceil(double x);
double fmod(double x, double y);
double sqrt(double x);
double pow(double x, double y);
