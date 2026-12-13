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
