// grep - print lines matching a pattern. Usage: grep [-in] pattern [file...]
// Exit status: 0 if any line matched, 1 if none, 2 on error.
#include <stdio.h>
#include <unistd.h>
#include <stdlib.h>
#include <string.h>

static char lower_of(char c)
{
    if (c >= 'A' && c <= 'Z')
        return (char)(c - 'A' + 'a');
    return c;
}

static int contains_ci(const char* line, const char* pat, int ignoreCase)
{
    int plen = (int)strlen(pat);
    if (plen == 0)
        return 1;
    for (int i = 0; line[i]; i++)
    {
        int ok = 1;
        for (int j = 0; j < plen; j++)
        {
            char a = line[i + j];
            char b = pat[j];
            if (ignoreCase)
            {
                a = lower_of(a);
                b = lower_of(b);
            }
            if (a != b || a == '\0')
            {
                ok = 0;
                break;
            }
        }
        if (ok)
            return 1;
    }
    return 0;
}

static void print_if_match(const char* line, int lineno, const char* pat, int ignoreCase,
                           int lineNumbers, const char* displayName, int* matchedAny)
{
    if (!contains_ci(line, pat, ignoreCase))
        return;
    *matchedAny = 1;
    if (displayName)
        printf("%s:", displayName);
    if (lineNumbers)
        printf("%d:", lineno);
    fputs(line, stdout);
    int len = (int)strlen(line);
    if (len == 0 || line[len - 1] != '\n')
        putchar('\n');
}

static int grep_stream(FILE* f, const char* pat, int ignoreCase, int lineNumbers,
                       const char* displayName, int* matchedAny)
{
    // Accumulate fgets() chunks into a grown buffer so that lines longer
    // than the chunk size are matched (and numbered) as single lines.
    size_t cap = 256;
    size_t len = 0;
    char* line = (char*)malloc(cap);
    if (!line)
        return 1;
    char chunk[256];
    int lineno = 0;
    while (fgets(chunk, sizeof(chunk), f))
    {
        size_t clen = strlen(chunk);
        if (len + clen + 1 > cap)
        {
            size_t ncap = cap;
            while (ncap < len + clen + 1)
                ncap *= 2;
            char* nb = (char*)realloc(line, ncap);
            if (!nb)
            {
                free(line);
                return 1;
            }
            line = nb;
            cap = ncap;
        }
        memcpy(line + len, chunk, clen);
        len += clen;
        line[len] = '\0';
        if (clen > 0 && chunk[clen - 1] == '\n')
        {
            lineno++;
            print_if_match(line, lineno, pat, ignoreCase, lineNumbers, displayName, matchedAny);
            len = 0;
        }
    }
    if (len > 0)
    {
        lineno++;
        print_if_match(line, lineno, pat, ignoreCase, lineNumbers, displayName, matchedAny);
    }
    free(line);
    return 0;
}

int main(int argc, char** argv, char** envp)
{
    (void)envp;
    int ignoreCase = 0;
    int lineNumbers = 0;
    int argi = 1;

    while (argi < argc && argv[argi][0] == '-' && argv[argi][1] != '\0')
    {
        int ok = 1;
        for (int i = 1; argv[argi][i]; i++)
        {
            if (argv[argi][i] == 'i')
                ignoreCase = 1;
            else if (argv[argi][i] == 'n')
                lineNumbers = 1;
            else
                ok = 0;
        }
        if (!ok)
        {
            puts("Usage: grep [-in] pattern [file...]");
            return 2;
        }
        argi++;
    }

    if (argi >= argc)
    {
        puts("Usage: grep [-in] pattern [file...]");
        return 2;
    }

    const char* pattern = argv[argi++];
    int matched = 0;
    int status = 0;

    if (argi >= argc)
    {
        grep_stream(stdin, pattern, ignoreCase, lineNumbers, (const char*)0, &matched);
    }
    else
    {
        int multi = (argc - argi) > 1;
        for (int i = argi; i < argc; i++)
        {
            FILE* f = fopen(argv[i], "r");
            if (!f)
            {
                printf("grep: cannot open '%s'\n", argv[i]);
                status = 2;
                continue;
            }
            grep_stream(f, pattern, ignoreCase, lineNumbers,
                        multi ? argv[i] : (const char*)0, &matched);
            fclose(f);
        }
    }

    if (status == 2)
        return 2;
    return matched ? 0 : 1;
}
