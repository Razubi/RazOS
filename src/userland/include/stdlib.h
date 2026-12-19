#pragma once
#include <stddef.h>
#include <stdint.h>

void* malloc(size_t size);
void* calloc(size_t nmemb, size_t size);
void* realloc(void* ptr, size_t size);
void free(void* ptr);
void* sbrk(intptr_t increment);

int atoi(const char* s);
long atol(const char* s);
long long atoll(const char* s);
double atof(const char* s);
long strtol(const char* s, char** endptr, int base);
unsigned long strtoul(const char* s, char** endptr, int base);
long long strtoll(const char* s, char** endptr, int base);
unsigned long long strtoull(const char* s, char** endptr, int base);
double strtod(const char* s, char** endptr);
float strtof(const char* s, char** endptr);
long double strtold(const char* s, char** endptr);
int abs(int x);
long labs(long x);
int rand(void);
void srand(unsigned int seed);
void exit(int status);
void qsort(void* base, size_t nmemb, size_t size,
           int (*compar)(const void*, const void*));
void* bsearch(const void* key, const void* base, size_t nmemb, size_t size,
              int (*compar)(const void*, const void*));

// No POSIX shell exists on RazOS, so system() cannot run commands: it
// returns -1 (and 1 for a NULL command, matching "no shell available").
int system(const char* command);

// Environment lookup (defined in libuser/syscalls.c; also in <unistd.h>).
char* getenv(const char* name);
