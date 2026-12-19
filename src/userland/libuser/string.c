#include <string.h>
#include <stddef.h>

size_t strlen(const char* s)
{
    size_t n = 0;
    while (s && s[n])
        n++;
    return n;
}

char* strcpy(char* dst, const char* src)
{
    size_t i = 0;
    while (src && src[i])
    {
        dst[i] = src[i];
        i++;
    }
    dst[i] = '\0';
    return dst;
}

char* strncpy(char* dst, const char* src, size_t n)
{
    size_t i = 0;
    while (i < n && src && src[i])
    {
        dst[i] = src[i];
        i++;
    }
    while (i < n)
        dst[i++] = '\0';
    return dst;
}

char* strcat(char* dst, const char* src)
{
    size_t d = strlen(dst);
    size_t i = 0;
    while (src && src[i])
        dst[d++] = src[i++];
    dst[d] = '\0';
    return dst;
}

char* strncat(char* dst, const char* src, size_t n)
{
    size_t d = strlen(dst);
    size_t i = 0;
    while (src && src[i] && i < n)
        dst[d++] = src[i++];
    dst[d] = '\0';
    return dst;
}

int strcmp(const char* a, const char* b)
{
    while (*a && *a == *b)
    {
        a++;
        b++;
    }
    return (int)(unsigned char)*a - (int)(unsigned char)*b;
}

int strncmp(const char* a, const char* b, size_t n)
{
    for (size_t i = 0; i < n; i++)
    {
        unsigned char ca = (unsigned char)a[i];
        unsigned char cb = (unsigned char)b[i];
        if (ca != cb)
            return (int)ca - (int)cb;
        if (ca == '\0')
            return 0;
    }
    return 0;
}

char* strchr(const char* s, int c)
{
    char ch = (char)c;
    while (s && *s)
    {
        if (*s == ch)
            return (char*)s;
        s++;
    }
    return ch == '\0' ? (char*)s : (char*)0;
}

char* strrchr(const char* s, int c)
{
    char ch = (char)c;
    const char* last = 0;
    if (!s)
        return 0;
    while (*s)
    {
        if (*s == ch)
            last = s;
        s++;
    }
    if (ch == '\0')
        last = s;
    return (char*)last;
}

char* strstr(const char* haystack, const char* needle)
{
    if (!haystack || !needle || needle[0] == '\0')
        return (char*)haystack;
    size_t nlen = strlen(needle);
    for (const char* p = haystack; *p; p++)
    {
        size_t i = 0;
        while (i < nlen && p[i] == needle[i])
            i++;
        if (i == nlen)
            return (char*)p;
    }
    return (char*)0;
}

void* memcpy(void* dst, const void* src, size_t n)
{
    unsigned char* d = (unsigned char*)dst;
    const unsigned char* s = (const unsigned char*)src;
    for (size_t i = 0; i < n; i++)
        d[i] = s[i];
    return dst;
}

void* memmove(void* dst, const void* src, size_t n)
{
    unsigned char* d = (unsigned char*)dst;
    const unsigned char* s = (const unsigned char*)src;
    if (d < s)
    {
        for (size_t i = 0; i < n; i++)
            d[i] = s[i];
    }
    else
    {
        for (size_t i = n; i > 0; i--)
            d[i - 1] = s[i - 1];
    }
    return dst;
}

void* memset(void* dst, int v, size_t n)
{
    unsigned char* d = (unsigned char*)dst;
    for (size_t i = 0; i < n; i++)
        d[i] = (unsigned char)v;
    return dst;
}

int memcmp(const void* a, const void* b, size_t n)
{
    const unsigned char* x = (const unsigned char*)a;
    const unsigned char* y = (const unsigned char*)b;
    for (size_t i = 0; i < n; i++)
    {
        if (x[i] != y[i])
            return (int)x[i] - (int)y[i];
    }
    return 0;
}

#include <stdlib.h>

void* memchr(const void* s, int c, size_t n)
{
    const unsigned char* p = (const unsigned char*)s;
    unsigned char ch = (unsigned char)c;
    for (size_t i = 0; i < n; i++)
        if (p[i] == ch) return (void*)(p + i);
    return (void*)0;
}

char* strdup(const char* s)
{
    if (!s) return (char*)0;
    size_t n = strlen(s) + 1;
    char* d = (char*)malloc(n);
    if (d) memcpy(d, s, n);
    return d;
}

static char* g_strtok_next = 0;

char* strtok(char* s, const char* delim)
{
    if (s) g_strtok_next = s;
    if (!g_strtok_next) return (char*)0;
    char* p = g_strtok_next;
    while (*p && strchr(delim, *p)) p++;
    if (*p == '\0') { g_strtok_next = 0; return (char*)0; }
    char* start = p;
    while (*p && !strchr(delim, *p)) p++;
    if (*p) { *p = '\0'; g_strtok_next = p + 1; }
    else g_strtok_next = 0;
    return start;
}

static int _lower(int c)
{
    return (c >= 'A' && c <= 'Z') ? c - 'A' + 'a' : c;
}

int strcasecmp(const char* a, const char* b)
{
    while (*a && *b)
    {
        int da = _lower((unsigned char)*a);
        int db = _lower((unsigned char)*b);
        if (da != db) return da - db;
        a++; b++;
    }
    return _lower((unsigned char)*a) - _lower((unsigned char)*b);
}

int strncasecmp(const char* a, const char* b, size_t n)
{
    for (size_t i = 0; i < n; i++)
    {
        int da = _lower((unsigned char)a[i]);
        int db = _lower((unsigned char)b[i]);
        if (da != db) return da - db;
        if (a[i] == '\0') return 0;
    }
    return 0;
}

size_t strspn(const char* s, const char* accept)
{
    size_t n = 0;
    while (s[n] && strchr(accept, s[n])) n++;
    return n;
}

size_t strcspn(const char* s, const char* reject)
{
    size_t n = 0;
    while (s[n] && !strchr(reject, s[n])) n++;
    return n;
}

char* strpbrk(const char* s, const char* accept)
{
    for (; *s; s++)
        if (strchr(accept, *s)) return (char*)s;
    return (char*)0;
}
