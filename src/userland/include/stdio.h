#pragma once
#include <stdint.h>
#include <stddef.h>
#include <stdarg.h>

// Tiny libc-free stdio for user programs. printf/fprintf stream formatted
// output to the stream's fd with no fixed size cap (output is chunked);
// snprintf/sprintf keep buffer semantics with the given size cap.
// Supported specifiers: %s %c %d %i %u %x %X %p %% with optional l/ll length modifiers.
// No width/precision support yet. FILE* streams are unbuffered.
// Note: fgets() returns NULL on a non-blocking stdin with no input ready.

typedef struct FILE FILE;

extern FILE* stdin;
extern FILE* stdout;
extern FILE* stderr;

// ISO C stdio constants (fseek whence values).
#ifndef SEEK_SET
#define SEEK_SET 0
#define SEEK_CUR 1
#define SEEK_END 2
#endif

#define EOF (-1)

int putchar(int c);
void puts(const char* str);
int printf(const char* fmt, ...);

FILE* fopen(const char* path, const char* mode);
FILE* fdopen(int fd, const char* mode);
int fclose(FILE* stream);
int fseek(FILE* stream, long offset, int whence);
long ftell(FILE* stream);
void rewind(FILE* stream);
size_t fread(void* ptr, size_t size, size_t nmemb, FILE* stream);
size_t fwrite(const void* ptr, size_t size, size_t nmemb, FILE* stream);
char* fgets(char* s, int size, FILE* stream);
int fputs(const char* s, FILE* stream);
int fputc(int c, FILE* stream);
int fflush(FILE* stream);

int fprintf(FILE* stream, const char* fmt, ...);
int vfprintf(FILE* stream, const char* fmt, va_list ap);
int sprintf(char* str, const char* fmt, ...);
int snprintf(char* str, size_t size, const char* fmt, ...);
int vsnprintf(char* str, size_t size, const char* fmt, va_list ap);
int sscanf(const char* str, const char* fmt, ...);
int remove(const char* path);
int rename(const char* oldPath, const char* newPath);
