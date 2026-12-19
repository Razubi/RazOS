// sscanf - minimal formatted input parsing for RazOS.
//
// Supported conversions: %d %i %u %x %X %o %s %c, with an optional
// assignment-suppression '*' and the l/h length modifiers (the target
// pointer type is int/long for the integer conversions either way, matching
// the promoted argument types on i386). Literal characters (including
// whitespace, which matches any run of input whitespace) must match exactly.

#include <stdio.h>
#include <stdarg.h>
#include <stddef.h>

// Parse an unsigned integer with the given base (0 = auto-detect).
// Advances *ps past the digits. Returns 1 when at least one digit was read.
static int scan_uint(const char** ps, int base, unsigned long* out)
{
    const char* s = *ps;
    while (*s == ' ' || *s == '\t' || *s == '\n' || *s == '\r')
        s++;
    int neg = 0;
    if (*s == '+' || *s == '-')
    {
        neg = (*s == '-');
        s++;
    }
    if (base == 0)
    {
        if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X'))
        {
            base = 16;
            s += 2;
        }
        else if (s[0] == '0')
        {
            base = 8;
        }
        else
        {
            base = 10;
        }
    }
    else if (base == 16 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X'))
    {
        s += 2;
    }

    unsigned long v = 0;
    int any = 0;
    for (;;)
    {
        int d;
        if (*s >= '0' && *s <= '9')
            d = *s - '0';
        else if (*s >= 'a' && *s <= 'z')
            d = *s - 'a' + 10;
        else if (*s >= 'A' && *s <= 'Z')
            d = *s - 'A' + 10;
        else
            break;
        if (d >= base)
            break;
        v = v * (unsigned long)base + (unsigned long)d;
        any = 1;
        s++;
    }
    if (!any)
        return 0;
    *out = neg ? (unsigned long)(-(long)v) : v;
    *ps = s;
    return 1;
}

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
            while (*s == ' ' || *s == '\t' || *s == '\n' || *s == '\r')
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
        if (*fmt == '%')
        {
            if (*s != '%')
                break;
            s++;
            fmt++;
            continue;
        }
        int suppress = 0;
        if (*fmt == '*')
        {
            suppress = 1;
            fmt++;
        }
        while (*fmt == 'l' || *fmt == 'h')
            fmt++;
        char conv = *fmt++;

        if (conv == 'c')
        {
            char c = *s;
            if (c == '\0')
                break;
            if (!suppress)
                *va_arg(ap, char*) = c;
            s++;
            matched++;
            continue;
        }

        if (conv == 's')
        {
            while (*s == ' ' || *s == '\t' || *s == '\n' || *s == '\r')
                s++;
            if (*s == '\0')
                break;
            char* out = suppress ? NULL : va_arg(ap, char*);
            while (*s && *s != ' ' && *s != '\t' && *s != '\n' && *s != '\r')
            {
                if (out)
                    *out++ = *s;
                s++;
            }
            if (out)
                *out = '\0';
            matched++;
            continue;
        }

        int base;
        switch (conv)
        {
            case 'd': base = 10; break;
            case 'i': base = 0;  break;
            case 'u': base = 10; break;
            case 'x':
            case 'X': base = 16; break;
            case 'o': base = 8;  break;
            default:
                // Unsupported conversion: stop like a failed literal.
                va_end(ap);
                return matched;
        }

        unsigned long v;
        if (!scan_uint(&s, base, &v))
            break;
        if (!suppress)
            *va_arg(ap, int*) = (int)v;
        matched++;
    }

    va_end(ap);
    return matched;
}
