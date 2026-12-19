#pragma once

/* Minimal math library for RazOS user programs. */

#define HUGE_VAL (__builtin_huge_val())
#define INFINITY (__builtin_inff())
#define NAN (__builtin_nanf(""))

#define isnan(x) __builtin_isnan(x)
#define isinf(x) __builtin_isinf_sign(x)
#define isfinite(x) __builtin_isfinite(x)
#define signbit(x) __builtin_signbit(x)

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

double fabs(double x);
float fabsf(float x);
double ldexp(double x, int exp);
double frexp(double x, int* exp);
double floor(double x);
double ceil(double x);
float floorf(float x);
float ceilf(float x);
double fmod(double x, double y);
double sqrt(double x);
float sqrtf(float x);
double pow(double x, double y);
double sin(double x);
double cos(double x);
double tan(double x);
double atan(double x);
double atan2(double y, double x);
float sinf(float x);
float cosf(float x);
