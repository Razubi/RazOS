#pragma once

// Minimal ctype replacements (header-only static inline).

static inline int isdigit(char c)
{
    return c >= '0' && c <= '9';
}

static inline int isalpha(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

static inline int isalnum(char c)
{
    return isdigit(c) || isalpha(c);
}

static inline int isspace(char c)
{
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f';
}

static inline int isupper(char c)
{
    return c >= 'A' && c <= 'Z';
}

static inline int islower(char c)
{
    return c >= 'a' && c <= 'z';
}

static inline int isprint(char c)
{
    return c >= 32 && c <= 126;
}

static inline char toupper(char c)
{
    return (c >= 'a' && c <= 'z') ? (char)(c - 'a' + 'A') : c;
}

static inline char tolower(char c)
{
    return (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : c;
}
