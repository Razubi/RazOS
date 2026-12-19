#pragma once
// Minimal <assert.h> for RazOS.

#ifdef NDEBUG
#define assert(expr) ((void)0)
#else
void __assert_fail(const char* expr, const char* file, int line)
    __attribute__((noreturn));
#define assert(expr) ((expr) ? (void)0 : __assert_fail(#expr, __FILE__, __LINE__))
#endif
